/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Odyssey (VPro) graphics board in the Fuel's graphics slot, the VPro
 * target the SN1 tests share. The register contract under test is the
 * board's, not the machine's.
 *
 * Each test pins one step of the ladder the stock IP35 firmware and the
 * IRIX IP35 graphics driver walk before they will claim the board, plus
 * the rule that everything past that ladder stays visibly unmodeled.
 */
#include "qemu/osdep.h"
#include <math.h>
#include "qemu/bswap.h"
#include "libqtest.h"
#include "prereq.h"
#include "gpu-prereq.h"
#include "display-shm-viewer.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "qapi/error.h"
#include "qobject/qlist.h"
#include "sgi-raster-bands.h"
#include "sgi-test.h"
#include "sgi-mips-emit.h"
#include "sgi-migrate.h"

/*
 * The board's register contract: its own property defaults, which -global
 * changes here, rather than the catalogue's V12, which a launch takes.
 */
#define MACHINE "-M fuel,x-uncatalogued-graphics=on " \
                "-cpu R14000 -smp 1 -m 512M -S " \
                "-device sgi-odyssey,slot=widget-13,x-engine-inline=on"

/*
 * The graphics slot's crosstalk position, repeated from the machine's own
 * selection rather than borrowed from it: XBridge widget 13, where a Fuel
 * IRIX inventory and an OpenBSD capture both report the board.
 */
#define SLOT 13
#define WIDGET (SPACE_IO + (uint64_t)SLOT * UINT64_C(0x1000000))
#define BOARD "/machine/module0/graphics-slot"

#define ODSY_IDENTITY 0x0004
#define ODSY_STATUS 0x000c
#define ODSY_CONTROL 0x0024
#define ODSY_XT_REQ_TIMEOUT 0x002c
#define ODSY_INT_DEST_UPPER 0x0034
#define ODSY_INT_DEST_LOWER 0x003c
#define ODSY_ERROR_COMMAND 0x0044
#define ODSY_RESET_CONTROL 0x100c
#define ODSY_MEMORY_CONTROL 0x1004
#define ODSY_INTR_FLAGS 0x1014
#define ODSY_INTR_CLEAR 0x101c
#define ODSY_INTR_ENABLE_SET 0x1034
#define ODSY_INTR_ENABLE_CLEAR 0x103c
#define ODSY_INTR_FIFO_LOW_WATER 0x00000200
/*
 * The mask the kernel driver's interrupt setup wrote, from the probe's
 * trace.
 */
#define ODSY_INTR_INIT_MASK 0x79e4259e
/*
 * The DMA-done flag, which the kernel driver's DMA submission clears
 * before a transfer.
 */
#define ODSY_INTR_DMA_DONE 0x00000800
/*
 * The routed-interrupt destination and per-source vector table, redeclared
 * here the same way ODSY_INT_DEST_UPPER/_LOWER above already is. Distinct
 * registers from those, used by the softsync, retrace and DMA-done sources
 * below.
 */
#define ODSY_ROUTE_DEST_UPPER 0x1044
#define ODSY_ROUTE_DEST_LOWER 0x104c
#define ODSY_ROUTE_VECTORS 0x1054
#define ODSY_ROUTE_VECTOR_SOFTSYNC_SHIFT 24
#define ODSY_ROUTE_VECTOR_RETRACE_SHIFT 16
#define ODSY_ROUTE_VECTOR_DMA_SHIFT 8
#define ODSY_STATUS0 0x1064
#define ODSY_MEMORY_CONFIG 0x106c
#define ODSY_FLCTL_CONFIG 0x1070
#define ODSY_FLCTL_TARGET 0x1074
#define ODSY_SW_TOKEN 0x107c
#define ODSY_BUZZ_1 0x1078
#define ODSY_BUZZ_2 0x1088
#define ODSY_BUZZ_3 0x1098
#define ODSY_BUZZ_4 0x10a8
#define ODSY_BUZZ_5 0x10b8
#define ODSY_BUZZ_6 0x10c0
/*
 * The swap-control register bank (hw/misc/sgi-odyssey.c), redeclared here the
 * same way every register offset above already is. Each is a mask with one
 * bit per window: ODSY_SWAP_ARM the windows to flip at the next retrace,
 * ODSY_SWAP_CONTROL/_COMPANION the windows set to buffer 1/0 at once, and
 * ODSY_DISPLAYED_BUFFER the buffer each window shows, read back by the
 * driver's retrace ISR.
 */
#define ODSY_SWAP_ARM 0x10b4
#define ODSY_SWAP_PENDING 0x10bc
#define ODSY_SWAP_CONTROL 0x10c4
#define ODSY_SWAP_CONTROL_COMPANION 0x10cc
#define ODSY_DISPLAYED_BUFFER 0x10d4
/* The one-hot per-window arm bit (bit 24) the capture saw written. */
#define ODSY_SWAP_ARM_BIT 0x01000000
#define ODSY_NIC 0x10d8
/*
 * The DMA-sync command's (ODSY_CMD_HOST_WRITE_SELECT below) host-write
 * base, redeclared here the same way every register offset above already
 * is.
 */
#define ODSY_HOST_WRITE_ADDR_UPPER 0x4034
#define ODSY_HOST_WRITE_ADDR_LOWER 0x403c
#define ODSY_CMD_FIFO 0x110000

/*
 * The kernel driver's context switch save address and completion port,
 * redeclared here the same way every register offset above already is.
 * ODSY_CTX_SWITCH_WORD is the probe's boot-trace word: opcode 7 in bits
 * 47:40, the valid bit set, a new context id of 1 in bits 31:16.
 * ODSY_CTX_SWITCH_DONE_OFFSET is the driver's own poll offset into the
 * shadow page ODSY_CTX_SHADOW_ADDR_UPPER/_LOWER names.
 */
#define ODSY_CTX_SHADOW_ADDR_UPPER 0x4004
#define ODSY_CTX_SHADOW_ADDR_LOWER 0x400c
#define ODSY_CTX_SWITCH_PORT 0x118000
#define ODSY_CTX_SWITCH_DONE_OFFSET 0x8fc
#define ODSY_CTX_SWITCH_WORD UINT64_C(0x0000070000010001)

/*
 * The interrupt-packet destination's bit layout, redeclared here at the
 * qtest boundary the same way every register offset above already is
 * (hw/misc/sgi-odyssey.c's own ODSY_INT_DEST_* constants).
 */
#define ODSY_HUB_INT_MODIFY_SET 0x00000100
#define ODSY_INT_DEST_VECTOR_SHIFT 24

/*
 * This node's own Processor Interface PENDING_MODIFY/PENDING_0 pair, at the
 * CPU-relative offsets tests/qtest/sn1-address-map-test.c's own
 * BEDROCK_NODE0/PI_PENDING_MODIFY/PI_PENDING_0 constants reach the same
 * registers through (hw/misc/sgi-bedrock-pi.c).
 */
#define BEDROCK_NODE0 (SPACE_IO + UINT64_C(0x01800000))
#define PI_PENDING_MODIFY 0x90
#define PI_PENDING_0 0x98

/*
 * The same node's memory-controller "installed banks" register, at the
 * CPU-relative offset tests/qtest/sn1-address-map-test.c's own
 * BEDROCK_MD_MEMORY_CONFIG constant reaches. Real firmware programs this
 * before touching RAM; a halted board_start() board never runs that
 * firmware, so a test that DMAs into guest RAM has to install a bank
 * itself first, or every address in it resolves as an unassigned hole
 * rather than memory. The Fuel fits 256 MB in each of locational banks 0
 * and 1 (size code 3, both enabled), which need no software-bank selection
 * to put RAM at physical 0.
 */
#define BEDROCK_MD_MEMORY_CONFIG UINT64_C(0x780008)
#define BEDROCK_MD_INSTALLED_BANKS UINT64_C(0x33)

/*
 * The crosstalk register-packet address for that same PENDING_MODIFY
 * register, in the format a widget's own outbound packet carries rather
 * than the CPU-relative format above: bit 47 selects register space, node
 * 0 in bits 46:39 is zero, and the low 39 bits are this node's own hub
 * window (0x1800000, II_XIO_HUB_WINDOW) with the register offset folded in
 * (hw/misc/sgi-bedrock-io.c's ii_inbound_register()). The canonical XIO
 * link carries a destination-prefixed packet space: widget 0xa names the
 * XBridge host port, with the complete address in its low 48 bits.
 */
#define BEDROCK_PACKET_PI_PENDING_MODIFY \
    ((UINT64_C(1) << 47) | UINT64_C(0x1800000) | PI_PENDING_MODIFY)

/* An arbitrary vector distinct from any bit these tests check elsewhere. */
#define ODSY_TEST_VECTOR 5
#define ODSY_TEST_DEST_WIDGET 0xa
#define ODSY_TEST_PACKET_FABRIC_ADDRESS \
    (((uint64_t)ODSY_TEST_DEST_WIDGET << 48) | \
     BEDROCK_PACKET_PI_PENDING_MODIFY)
#define ODSY_TEST_INT_DEST_UPPER \
    ((ODSY_TEST_VECTOR << ODSY_INT_DEST_VECTOR_SHIFT) | \
     (ODSY_TEST_DEST_WIDGET << 16) | \
     (uint32_t)(BEDROCK_PACKET_PI_PENDING_MODIFY >> 32))
#define ODSY_TEST_INT_DEST_LOWER \
    (uint32_t)BEDROCK_PACKET_PI_PENDING_MODIFY

/*
 * The same destination, programmed through the routed-interrupt table
 * instead: a distinct vector so a test can tell which path a packet came
 * through. Widget bits 28:25 select the board-linked fabric's host port;
 * bits 15:0 hold the address's high 16 bits.
 */
#define ODSY_TEST_SOFTSYNC_VECTOR 9
#define ODSY_TEST_ROUTE_DEST_UPPER \
    ((ODSY_TEST_DEST_WIDGET << 25) | \
     (uint32_t)(BEDROCK_PACKET_PI_PENDING_MODIFY >> 32))
#define ODSY_TEST_ROUTE_DEST_LOWER \
    (uint32_t)BEDROCK_PACKET_PI_PENDING_MODIFY
#define ODSY_TEST_RETRACE_VECTOR 7
#define ODSY_TEST_DMA_VECTOR 6
/* The flag source, low water among it, takes the low byte. */
#define ODSY_TEST_ROUTE_VECTORS \
    ((ODSY_TEST_SOFTSYNC_VECTOR << ODSY_ROUTE_VECTOR_SOFTSYNC_SHIFT) | \
     (ODSY_TEST_RETRACE_VECTOR << ODSY_ROUTE_VECTOR_RETRACE_SHIFT) | \
     (ODSY_TEST_DMA_VECTOR << ODSY_ROUTE_VECTOR_DMA_SHIFT) | \
     ODSY_TEST_VECTOR)

/*
 * The command-FIFO grammar's recognized words, redeclared here at the
 * qtest boundary the same way every register offset above already is.
 * hw/misc/sgi-odyssey.c describes each against OpenBSD's public odyssey(4)
 * driver.
 */
#define ODSY_CMD_GL_BEGIN 0x00014400
#define ODSY_CMD_GL_END 0x00014001
#define ODSY_CMD_GL_COLOR_3UB 0xc580cc08
#define ODSY_CMD_GL_VERTEX_2I 0x8080c800
#define ODSY_CMD_GL_QUADS 0x00000007
#define ODSY_CMD_QUICK_FLUSH_1 0x00010443
#define ODSY_CMD_QUICK_FLUSH_ARG 0x000000fa
#define ODSY_CMD_STROBE 0x00010046
/*
 * The real copy-rect sequence's register-select prefix and its one
 * operand, immediately ahead of the true trigger below -- not the trigger
 * itself (see ODSY_CMD_COPY_RECT_TRIGGER's own comment).
 */
#define ODSY_CMD_COPY_RECT_PREFIX 0x00010658
#define ODSY_CMD_COPY_RECT_PREFIX_ARG 0x00120000
#define ODSY_CMD_COPY_RECT_TRIGGER 0x00002031
/*
 * The one-bit pattern-quad text path, redeclared here the same way every
 * register-select above is. 0x3c4e loads pattern buffer words 0-15 and 0x3c4f
 * words 16-31 (a 16-word burst each, bit-field arity 15 -> 16); 0x043f
 * selects the shape (0x4 = 32x32) and 0x0404's bits 3 and 4 enable pattern
 * mode.
 */
#define ODSY_CMD_PATTERN_LOW 0x00013c4e
#define ODSY_CMD_PATTERN_HIGH 0x00013c4f
#define ODSY_CMD_PATTERN_SHAPE 0x0001043f
#define ODSY_CMD_PATTERN_MODE 0x00010404
#define ODSY_PATTERN_SHAPE_32X32 0x4
#define ODSY_PATTERN_MODE_ENABLE 0x18

/*
 * The BEGIN-0xa image raster path: a transfer-trigger state word, BEGIN with
 * primitive 0xa, the 0xcf80a92f box record's ten floats, a (0, 0) vertex, a
 * transfer header and its tail, then the pixel bursts. A burst word is
 * 0x00014000 | (words - words/16) << 10 | fmt (fmt 0x11 one RGB pixel per
 * word, 0x10 four colour indices per word); the header's bits 23:20 hold the
 * group's pixel count, 15 standing for 16.
 */
#define ODSY_CMD_IMAGE_STATE 0x2900812fu
#define ODSY_CMD_IMAGE_PRIMITIVE 0x0000000au
#define ODSY_CMD_IMAGE_BOX 0xcf80a92fu
#define ODSY_CMD_IMAGE_HEADER 0x00004570u
#define ODSY_CMD_IMAGE_HEADER_TAIL 0x00000071u
#define ODSY_IMAGE_FMT_CI 0x10u
#define ODSY_IMAGE_FMT_RGB 0x11u
#define ODSY_IMAGE_FMT_SHORT 0x12u
#define ODSY_IMAGE_BURST(words, fmt) \
    (0x00014000u | (uint32_t)(((words) - (words) / 16) << 10) | (fmt))
#define ODSY_IMAGE_HEADER_OP(group_len, fmt_low) \
    ((uint32_t)(((group_len) == 16 ? 15 : (group_len)) << 20) | (fmt_low))

/*
 * The host-write/sync command the kernel driver's DMA completion wait
 * uses: a register-select word for ODSY_REG_HOST_WRITE (0x0a5a), then two
 * operands, op0 = slot | ODSY_CMD_HOST_WRITE_INTERRUPT, op1 = a 16-bit
 * token.
 */
#define ODSY_CMD_HOST_WRITE_SELECT 0x00010a5a
#define ODSY_CMD_HOST_WRITE_INTERRUPT 0x8000

/*
 * The page-table pixel/texture DMA descriptor (hw/misc/sgi-odyssey.c). Two
 * 64-bit doublewords through the command FIFO: the opcode (0xe01 for an image
 * transfer in either direction, 0xe03 from the diagnostic region path only)
 * over the packed high half of the table's physical address, then the packed
 * low half over a zero word (dma_descriptor() below packs it). A
 * translation-table entry is (byte_address << 16) | length, 16 KiB pages, the
 * first entry possibly starting part-way into its page, terminated by a
 * zero-length entry, the whole thing past a 0x20-byte header.
 */
#define ODSY_CMD_DMA_IMAGE 0x00000e01u
#define ODSY_CMD_DMA_REGION 0x00000e03u
/*
 * The two buffer-select doublewords pushed ahead of a swap
 * (hw/misc/sgi-odyssey.c): each 8-byte store reaches the interpreter as an
 * opcode word (0x608/0x609) plus one operand word (0x2000 in the capture).
 * Recognized so it is consumed cleanly, not reported as unmodeled.
 */
#define ODSY_CMD_SWAP_SYNC_A 0x00000608u
#define ODSY_CMD_SWAP_SYNC_B 0x00000609u
#define ODSY_CMD_SWAP_SYNC_OPERAND 0x00002000u
#define ODSY_DMA_TABLE_HEADER 0x20
#define ODSY_DMA_PAGE_SIZE 0x4000
#define ODSY_DMA_PTE(addr, len) (((uint64_t)(addr) << 16) | (uint16_t)(len))
/*
 * The table header's control word (word 7, byte offset 0x1c): bits 18:16 the
 * bytes-per-pixel code (1 = 4 bytes, 5 = 1 byte), bit 31 the request for the
 * DMA-done interrupt.
 */
#define ODSY_DMA_HDR_CONTROL 0x1c
#define ODSY_DMA_IRQ_REQUEST 0x80000000u

/*
 * Reset values the stock IP35 BaseIO PROM's graphics diagnostic expects of a
 * healthy Tezro board. The Buzz registers carry no established reference and
 * reset to zero.
 */
#define XT_REQ_TIMEOUT_RESET 0x000fffff
#define FLCTL_CONFIG_RESET 0x0001c000

/*
 * The display back end's indexed register file: a 64-bit push to the selector
 * port, read back through its own per-index window. Only the opt port's I2C
 * command/status pair is exercised here; the note's two worked transfers both
 * run on it.
 */
#define ODSY_BACKEND_SELECT 0x400000
#define ODSY_CFIFO_SELFTEST 0x201594
#define ODSY_I2C_OPT_CMD 0x233a00
#define ODSY_I2C_OPT_STATUS 0x233a08
#define ODSY_I2C_OPT_SELECTOR 0x39d00001u
#define ODSY_I2C_MAIN_CMD 0x233c00
#define ODSY_I2C_MAIN_STATUS 0x233c08
#define ODSY_I2C_MAIN_SELECTOR 0x39e00001u
#define ODSY_BACKEND_VERSION 0x23380c

/*
 * Bits 13:10 of the status word: the engine-state field the kernel driver's
 * I2C engine reset polls.
 */
#define ODSY_I2C_STATE_SHIFT 10
#define ODSY_I2C_STATE_MASK (0xfu << ODSY_I2C_STATE_SHIFT)

/*
 * The backend word stream's counted-record headers (tag 0b11 in bits 29:28,
 * index in bits 27:14, count in bits 13:0) and the colour-index fill word,
 * redeclared here the same way every register offset above already is
 * (hw/misc/sgi-odyssey.c). ODSY_BACKEND_DISPMODE_DID1 selects drawable 1's
 * display-mode register (index 0x2901, count 1), and ODSY_BACKEND_DISPMODE_DID0
 * drawable 0's, the id every pixel has until an id-plane write; its data word
 * ODSY_DISPMODE_GROUP17 names group 17, the only populated colormap in the
 * trace, at base 0x1100. ODSY_BACKEND_CMAP_HDR opens a three-entry record at
 * that base, and ODSY_BACKEND_PAD is a count-0 no-op record.
 */
#define ODSY_BACKEND_DISPMODE_DID0 0x3a400001u
#define ODSY_BACKEND_DISPMODE_DID1 0x3a404001u
#define ODSY_DISPMODE_GROUP17 0x004b5f10u
#define ODSY_BACKEND_CMAP_HDR 0x34400003u
#define ODSY_BACKEND_PAD 0x30000000u
#define ODSY_LUT_RED 0x3ff00000u
#define ODSY_LUT_GREEN 0x000ffc00u
#define ODSY_LUT_BLUE 0x000003ffu
#define ODSY_CMD_GL_COLOR_INDEX 0xc580c406u

/*
 * The drawable-id plane write path, redeclared here the same way every
 * command word above is. The X server's drawable-id plane write sends a
 * 0x1017 destination-select block whose third operand is ODSY_DEST_ID_PLANES,
 * a 0x1023 plane-mask block whose first operand is the write mask << 12, and
 * a COLOR_INDEX word carrying the drawable id << 3. A colour fill instead
 * carries ODSY_DEST_COLOUR_INDEX as the 0x1017 third operand, which is what
 * un-selects the id-plane path for the fills that follow.
 * ODSY_BACKEND_DISPMODE_DID24 selects drawable 24's display-mode register
 * (index 0x2918); ODSY_DISPMODE_GROUP18 names group 18 (base 0x1200).
 */
#define ODSY_CMD_DEST_SELECT 0x00011017u
#define ODSY_CMD_PLANE_MASK 0x00011023u
#define ODSY_DEST_ID_PLANES 0x20080080u
#define ODSY_DEST_COLOUR_INDEX 0x20086a00u
#define ODSY_BACKEND_DISPMODE_DID24 0x3a460001u
#define ODSY_DISPMODE_GROUP18 0x00000120u

/*
 * Crosstalk part 0xc013, manufacturer 0x023, revision nibble 0xa -- the
 * value a live V12 board (030-1611-001 rev C) answers, and the model's
 * default.
 */
#define IDENTITY_DEFAULT 0xac013047

#define NIC_LEVEL (1u << 0)
#define NIC_DONE (1u << 1)
#define NIC_PULSE(n) ((uint32_t)(n) << 10)
#define NIC_SAMPLE(n) ((uint32_t)(n) << 2)

/*
 * The machine refuses to build without a firmware payload. Nothing here
 * executes it -- every test starts halted and drives the board over the
 * test protocol -- so an erased image is enough.
 */
static char *prom_path;

static char *create_prom(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    char *path = NULL;
    int fd;

    fd = g_file_open_tmp("sn1-odyssey-prom-XXXXXX.bin", &path, &error);
    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, image, PROM_SIZE), ==, (ssize_t)PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    return path;
}

/*
 * Most cases need a board in its reset state, not a newly started machine,
 * and starting one costs ten times what a system reset does. Cases
 * registered with add_case() share one machine, reset before each use;
 * add_fresh_case() gives a case machines of its own.
 *
 * Each shared case was checked once against a migration of its machine
 * taken before the case ran: after the case and a system reset, every
 * device section of the stream matched byte for byte, and every guest page
 * matched. A reset does not clear memory, so a case that writes guest
 * memory, directly or through the board's DMA, stays fresh. So does a case
 * that migrates its machine, reads the board's last-interrupt record (a
 * host-only value no reset touches), starts the machine with options, or
 * is about the state a machine starts in. The host-only pixel and object
 * selectors are not machine state either, so they are put back here.
 */
static QTestState *shared_board;
static bool shared_case;
static bool shared_in_use;

/*
 * ODSY_TEST_GPU=1 runs every case with the engine's GPU unit on, on lavapipe
 * unless the caller sets SGI_GPU (main).
 */
static QTestState *board_launch(const char *extra)
{
    g_autofree char *quoted = g_shell_quote(prom_path);
    const char *gpu = g_getenv("ODSY_TEST_GPU") ?
        " -global sgi-odyssey.x-gpu=on" : "";

    return qtest_initf(MACHINE " -bios %s%s%s", quoted, gpu, extra);
}

static QTestState *board_start(const char *extra)
{
    if (!shared_case || *extra || shared_in_use) {
        return board_launch(extra);
    }
    shared_in_use = true;
    if (!shared_board) {
        shared_board = board_launch("");
        return shared_board;
    }
    qtest_system_reset(shared_board);
    return shared_board;
}

static void board_quit(QTestState *qts)
{
    if (qts == shared_board) {
        shared_in_use = false;
    } else {
        qtest_quit(qts);
    }
}

static void shared_case_run(gconstpointer data)
{
    shared_case = true;
    ((GTestFunc)data)();
    shared_case = false;
    g_assert_false(shared_in_use);
}

/* A running processor polls a mailbox and issues the requested stores. */
static void credit_emit(uint8_t *image, unsigned *pos, uint32_t word)
{
    stl_be_p(image + *pos, word);
    *pos += 4;
}

static void credit_li64(uint8_t *image, unsigned *pos, unsigned reg,
                        uint64_t value)
{
    credit_emit(image, pos, mips_ori(reg, 0, value >> 48));
    for (unsigned shift = 32; ; shift -= 16) {
        credit_emit(image, pos, mips_dsll(reg, reg, 16));
        credit_emit(image, pos, mips_ori(reg, reg, (value >> shift) & 0xffff));
        if (!shift) {
            break;
        }
    }
}

static void test_processor_credit_return(void)
{
    const uint64_t box = UINT64_C(0x180000);
    const uint64_t pi = SPACE_IO + UINT64_C(0x01800000);
    const unsigned ports[] = {
        ODSY_CMD_FIFO, 0x100000, ODSY_BACKEND_SELECT,
        ODSY_CTX_SWITCH_PORT, ODSY_CONTROL - 4,
    };
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *path = NULL;
    g_autoptr(GError) error = NULL;
    QTestState *qts;
    unsigned pos = 0x400, loop, branch;
    int fd;

    stl_be_p(image, 0x100000ff); /* branch to 0x400 */
    credit_emit(image, &pos, mips_mfc0(8, 12)); /* mfc0 t0, status */
    credit_emit(image, &pos, mips_ori(8, 8, 0x80)); /* 64-bit kernel addrs */
    credit_emit(image, &pos, mips_mtc0(8, 12)); /* mtc0 t0, status */
    for (unsigned i = 0; i < 4; i++) {
        credit_emit(image, &pos, 0);
    }
    credit_li64(image, &pos, 16, UINT64_C(0x9000000000000000) | box);
    loop = pos;
    credit_emit(image, &pos, mips_ld(9, 16, 0)); /* ld t1, 0(s0): store count */
    credit_emit(image, &pos, mips_branch(MIPS_OPC_BEQ, 9, 0, -2)); /* wait */
    credit_emit(image, &pos, 0);
    credit_emit(image, &pos, mips_ld(10, 16, 8)); /* ld t2, 8(s0): target */
    credit_emit(image, &pos, mips_sd(0, 10, 0)); /* sd zero, 0(t2) */
    credit_emit(image, &pos, mips_daddiu(9, 9, -1)); /* decrement count */
    credit_emit(image, &pos, mips_branch(MIPS_OPC_BNE, 9, 0, -3)); /* repeat */
    credit_emit(image, &pos, 0);
    credit_emit(image, &pos, mips_sd(0, 16, 0)); /* publish completion */
    branch = pos;
    credit_emit(image, &pos, mips_branch(MIPS_OPC_BEQ, 0, 0,
                                         ((int)loop - (int)branch - 4) / 4));
    credit_emit(image, &pos, 0);
    fd = g_file_open_tmp("odyssey-credit-prom-XXXXXX.bin", &path, &error);
    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, PROM_SIZE), ==, (ssize_t)PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf(MACHINE " -accel tcg,thread=multi -bios %s", path);
    unlink(path);
    qtest_writeq(qts, pi + 0x400140, SLOT);
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");

    for (unsigned enabled = 0; enabled < 2; enabled++) {
        for (unsigned i = 0; i < ARRAY_SIZE(ports); i++) {
            uint64_t address = (uint64_t)SLOT * 0x1000000 + ports[i];
            int64_t deadline = g_get_monotonic_time() + 30 * G_TIME_SPAN_SECOND;

            qtest_writeq(qts, pi + 0x300, (address & UINT64_C(0xfffffe0000)) |
                         (enabled ? UINT64_C(1) << 40 : 0));
            qtest_writeq(qts, pi + 0x308, 100);
            qtest_writeq(qts, SPACE_HUB + box + 8,
                         UINT64_C(0x9200000000000000) | address);
            qtest_writeq(qts, SPACE_HUB + box, 3);
            while (qtest_readq(qts, SPACE_HUB + box)) {
                g_assert_cmpint(g_get_monotonic_time(), <, deadline);
                g_usleep(1000);
            }
            g_test_message("port 0x%x counted=%u", ports[i], enabled);
            /* The engine returns a FIFO store's credit when it retires it. */
            while (qtest_readq(qts, pi + 0x308) != 100) {
                g_assert_cmpint(g_get_monotonic_time(), <, deadline);
                g_usleep(1000);
            }
        }
    }
    board_quit(qts);
}

static uint32_t reg_read(QTestState *qts, uint64_t off)
{
    return qtest_readl(qts, WIDGET + off);
}

static void reg_write(QTestState *qts, uint64_t off, uint32_t value)
{
    qtest_writel(qts, WIDGET + off, value);
}

/*
 * Where the flag source's interrupt goes: the routed destination, with the
 * flag vector in the low byte of the vector table.
 */
static void flag_dest_program(QTestState *qts)
{
    reg_write(qts, ODSY_ROUTE_DEST_UPPER, ODSY_TEST_ROUTE_DEST_UPPER);
    reg_write(qts, ODSY_ROUTE_DEST_LOWER, ODSY_TEST_ROUTE_DEST_LOWER);
    reg_write(qts, ODSY_ROUTE_VECTORS, ODSY_TEST_ROUTE_VECTORS);
}

/* The indexed register file's write port: (selector << 32) | data. */
static void i2c_push(QTestState *qts, uint32_t selector, uint32_t data)
{
    qtest_writeq(qts, WIDGET + ODSY_BACKEND_SELECT,
                 ((uint64_t)selector << 32) | data);
}

/*
 * The backend word stream (hw/misc/sgi-odyssey.c): an 8-byte store is two
 * words, upper half first; a 4-byte store is one word.
 */


/*
 * One command-FIFO word, in program order (odyssey_cmd_word(),
 * hw/misc/sgi-odyssey.c).
 */
static void cmd_push(QTestState *qts, uint32_t word)
{
    reg_write(qts, ODSY_CMD_FIFO, word);
}

/*
 * Two command-FIFO words as a single 64-bit store -- the width the FIFO
 * accepts alongside the 32-bit store cmd_push() above, upper half first
 * (odyssey_cmd_fifo_write(), hw/misc/sgi-odyssey.c).
 */
static void cmd_push64(QTestState *qts, uint32_t first, uint32_t second)
{
    qtest_writeq(qts, WIDGET + ODSY_CMD_FIFO,
                 ((uint64_t)first << 32) | second);
}

/*
 * One word to the per-context USER command FIFO (0x100000), the port an X
 * client's DDX pushes its drawing stream through. It carries the same grammar
 * as the kernel port cmd_push() above and reaches the same interpreter
 * (odyssey_write(), hw/misc/sgi-odyssey.c); the true-colour GL path is driven
 * here to mirror where a real client draws.
 */
#define ODSY_USER_CMD_FIFO 0x100000

static void user_cmd_push(QTestState *qts, uint32_t word)
{
    qtest_writel(qts, WIDGET + ODSY_USER_CMD_FIFO, word);
}

/*
 * The modeled framebuffer's host-only introspection: a fixed 1920x1200
 * surface (SGI_ODYSSEY_WIDTH/HEIGHT, include/hw/misc/sgi-odyssey.h), not a
 * guest-visible register. The command FIFO and data port stay
 * accept-and-trace only (test_unmodeled_offsets_are_visible), so this is
 * the only writer this increment has.
 */
static uint64_t odsy_qom_get_uint(QTestState *qts, const char *property)
{
    QDict *resp = qtest_qmp(qts,
        "{'execute': 'qom-get', 'arguments': {'path': %s, "
        "'property': %s}}", BOARD, property);
    uint64_t value;

    if (!qdict_haskey(resp, "return")) {
        g_autoptr(GString) s = qobject_to_json(QOBJECT(resp));
        g_error("qom-get %s failed: %s", property, s->str);
    }
    value = qdict_get_int(resp, "return");
    qobject_unref(resp);
    return value;
}




/*
 * The w x h block of plane pixels at (x, y), row-major into @out: the probe
 * odsy_test_pixel() makes, cheaper. Each row is one QMP read of the device's
 * x-test-pixel-row bulk property, a string of eight hex digits per pixel,
 * where odsy_test_pixel() takes three commands a pixel. QMP commands are
 * nearly all a scan costs.
 */




/*
 * What the display shows at (x, y), in the plane's 0xRRGGBBAA form with an
 * opaque alpha: the board resolves colour at scanout through the pixel's
 * drawable, display mode and lookup RAM, so a colour-index pixel's colour is
 * only visible here.
 */

/*
 * The identity gamma ramp at lookup-RAM 0x1a00 (the OpenBSD driver's ramp:
 * entry i holds i >> 2, ((i - 0x200) >> 1) + 0x80 or (i - 0x300) + 0x100
 * over the three ranges, in all three ten-bit channels) and drawable did's
 * display mode set to an RGB mode (group 26, the gamma table): what a guest
 * loads before any RGB pixel is visible. Out of reset the lookup RAM is
 * zero and the screen black. The mode is the X server's for its 24-bit
 * TrueColor visual, which shows every bit of each channel byte.
 */
#define ODSY_DISPMODE_RGB 0x005215a6u
#define ODSY_BACKEND_HDR(index, count) \
    (0x30000000u | ((uint32_t)(index) << 14) | (count))


/* Texel (x, y) of the board-memory object at base, as 0xRRGGBBAA. */



/* The "W H" of a screendump's PPM header. */

/*
 * One bit slot on the board-identity access register, with the widths
 * the stock IP35 PROM was captured composing: a long low drive is a bus
 * reset, a short one a write-one or a read, and one in between a
 * write-zero.
 */
static bool nic_slot(QTestState *qts, unsigned int pulse, unsigned int sample)
{
    uint32_t nic;

    reg_write(qts, ODSY_NIC, NIC_PULSE(pulse) | NIC_SAMPLE(sample));
    nic = reg_read(qts, ODSY_NIC);
    g_assert_cmphex(nic & NIC_DONE, ==, NIC_DONE);
    return nic & NIC_LEVEL;
}

#define NIC_RESET(q) nic_slot((q), 520, 65)
#define NIC_READ(q) nic_slot((q), 6, 13)
#define NIC_WRITE_ONE(q) nic_slot((q), 6, 13)
#define NIC_WRITE_ZERO(q) nic_slot((q), 80, 30)

static void nic_write_byte(QTestState *qts, uint8_t byte)
{
    unsigned int i;

    for (i = 0; i < 8; i++) {
        if ((byte >> i) & 1) {
            NIC_WRITE_ONE(qts);
        } else {
            NIC_WRITE_ZERO(qts);
        }
    }
}

static uint8_t nic_read_byte(QTestState *qts)
{
    unsigned int i;
    uint8_t byte = 0;

    for (i = 0; i < 8; i++) {
        if (NIC_READ(qts)) {
            byte |= 1u << i;
        }
    }
    return byte;
}

/* The identity the driver reads, and the revision nibble it dispatches on. */
static void test_identity_carries_part_and_revision(void)
{
    QTestState *qts = board_start("");

    g_assert_cmphex(reg_read(qts, ODSY_IDENTITY), ==, IDENTITY_DEFAULT);
    board_quit(qts);

    qts = board_start(" -global sgi-odyssey.revision=3");
    g_assert_cmphex(reg_read(qts, ODSY_IDENTITY), ==, 0x3c013047);
    board_quit(qts);
}

/*
 * A live V12 board reads back the same value at a configuration-block
 * register's base (the upper half) as at base+4 (the low half) across the whole
 * block, not only on the identity register. Pin that on identity and on a
 * second, unrelated register so the behavior is block-wide rather than
 * hardcoded to one offset.
 */
static void test_configuration_block_mirrors_both_halves(void)
{
    QTestState *qts = board_start("");

    g_assert_cmphex(qtest_readl(qts, WIDGET + 0x0000), ==,
                     reg_read(qts, ODSY_IDENTITY));

    reg_write(qts, ODSY_CONTROL, 0x0f003200 | SLOT);
    g_assert_cmphex(qtest_readl(qts, WIDGET + 0x0020), ==,
                     reg_read(qts, ODSY_CONTROL));

    board_quit(qts);
}

/*
 * The driver recovers its own widget number from bits 3:0 of the control
 * register before anything writes it, so the reset value carries the
 * slot. The register itself is plain read/write, the way the Bridge's is:
 * nothing forces the nibble back.
 */
static void test_widget_control_reads_back(void)
{
    QTestState *qts = board_start("");

    g_assert_cmphex(reg_read(qts, ODSY_CONTROL) & 0xf, ==, SLOT);

    reg_write(qts, ODSY_CONTROL, 0x0f003200 | SLOT);
    g_assert_cmphex(reg_read(qts, ODSY_CONTROL), ==, 0x0f003200 | SLOT);
    reg_write(qts, ODSY_CONTROL, 0);
    g_assert_cmphex(reg_read(qts, ODSY_CONTROL), ==, 0);

    /* The error class the crosstalk error handler tests stays clear. */
    g_assert_cmphex(reg_read(qts, ODSY_STATUS) & 0x1c0, ==, 0);
    reg_write(qts, ODSY_ERROR_COMMAND, 0xffffffff);
    g_assert_cmphex(reg_read(qts, ODSY_ERROR_COMMAND), ==, 0);

    board_quit(qts);
}

/*
 * Memory size, bank count and column-address latency reach the driver
 * through one register. The IRIX 6.5.30 kernel decodes it as bits 31:30 the
 * size code (32, 64 or 128 MB), bit 29 set for four banks and clear for two,
 * and bit 28 set for latency 2 and clear for latency 3; gfxinfo prints those
 * values back. The zero low bits are the outstanding-operation count and the
 * data-FIFO level the driver waits on at nearly every step. Bit 24 is the
 * unexplained "don't-care copy field" a live V12 board reads as 0x1; the
 * model carries it as an unconditional constant, so it appears in every
 * value below. The default (128 MB, four banks, latency 3) is that board's
 * measured 0xa1000000, which gfxinfo on a real V12 prints as "Banks: 4,
 * CAS latency: 3".
 */
static void test_memory_configuration_follows_properties(void)
{
    QTestState *qts = board_start("");

    g_assert_cmphex(reg_read(qts, ODSY_MEMORY_CONFIG), ==, 0xa1000000);
    board_quit(qts);

    qts = board_start(" -global sgi-odyssey.memory-size=32"
                      " -global sgi-odyssey.memory-banks=2");
    g_assert_cmphex(reg_read(qts, ODSY_MEMORY_CONFIG), ==, 0x01000000);
    board_quit(qts);

    qts = board_start(" -global sgi-odyssey.memory-size=64"
                      " -global sgi-odyssey.memory-banks=4"
                      " -global sgi-odyssey.cas-latency=2");
    g_assert_cmphex(reg_read(qts, ODSY_MEMORY_CONFIG), ==, 0x71000000);
    board_quit(qts);

    qts = board_start(" -global sgi-odyssey.memory-size=64"
                      " -global sgi-odyssey.memory-banks=2"
                      " -global sgi-odyssey.cas-latency=2");
    g_assert_cmphex(reg_read(qts, ODSY_MEMORY_CONFIG), ==, 0x51000000);
    board_quit(qts);
}

/*
 * "product" presents each marketed board's identity. The IRIX 6.5.30
 * kernel turns widget revision 1-3 into BUZZ A and 9-15 into BUZZ B, and
 * gfxinfo prints the minor number as the revision's offset less one, so
 * revision 2 is "A.1" and revision 10 is "B.1". Public captures show A.1
 * on a V6, B.1 on a V10 and on a V12 (the measured 0xa), and PB&J 1 on
 * each; the V8's A.1 is inferred from its generation. The 128 MB boards
 * report four banks and the 32 MB boards two, the kernel's bit 29.
 */
static void test_profile_selects_identity_and_memory(void)
{
    static const struct {
        const char *profile;
        uint32_t identity;
        uint32_t memory_config;
    } cases[] = {
        { "v12", IDENTITY_DEFAULT, 0xa1000000 },
        { "v10", IDENTITY_DEFAULT, 0x01000000 },
        { "v8",  0x2c013047,       0xa1000000 },
        { "v6",  0x2c013047,       0x01000000 },
    };

    for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        g_autofree char *extra =
            g_strdup_printf(" -global sgi-odyssey.product=%s",
                            cases[i].profile);
        QTestState *qts = board_start(extra);

        g_assert_cmphex(reg_read(qts, ODSY_IDENTITY), ==, cases[i].identity);
        g_assert_cmphex(reg_read(qts, ODSY_MEMORY_CONFIG), ==,
                         cases[i].memory_config);
        board_quit(qts);
    }
}

/*
 * Bits 29 (four memory banks) and 28 (cas latency 2) of the memory
 * configuration word, decomposed from the V12 profile's measured
 * 0xa1000000: four banks (bit 29 set), latency 3 rather than 2 (bit 28
 * clear), the "Banks: 4, CAS latency: 3" a real V12's gfxinfo prints. Bits
 * 27:24 carry the constant "copy field" (ODSY_CONFIG_COPY_FIELD), that same
 * board's only established value for it.
 */
static void test_v12_profile_memory_word_bits(void)
{
    QTestState *qts = board_start(" -global sgi-odyssey.product=v12");
    uint32_t config = reg_read(qts, ODSY_MEMORY_CONFIG);

    g_assert_cmphex(config, ==, 0xa1000000);
    g_assert_cmphex(config & (1u << 29), ==, (1u << 29));
    g_assert_cmphex(config & (1u << 28), ==, 0);
    g_assert_cmphex((config >> 24) & 0xf, ==, 0x1);
    board_quit(qts);
}

/*
 * The kernel's reset: a pulse on +0x100c (0x200 or 0x16d, each of which
 * resets the board, then 0), then the memory controller set-up on +0x1004:
 * the widget master id in bits 22:19, then the strap's size (bits 4:3),
 * four-bank (bit 2) and CAS latency 2 (bit 1) fields, then bit 5 cleared,
 * set and cleared and bit 8 set. The memory controller writes are accepted
 * and logged by name under -d unimp rather than falling through to the
 * generic "not modeled" message, an unknown value on +0x100c is logged the
 * same way, the board keeps answering identity, and a set-up that agrees
 * with the strap word (the default V12 profile: 128 MB, four banks, CAS
 * latency 3) raises no mismatch; one that disagrees is reported.
 */

/*
 * gfxinfo's "PB&J version" is bits 2:0 of 0x23380c. Captured V6, V10 and
 * V12 boards all print 1, so every profile answers 1. A write is a guest
 * error, the same as every other read-only register in this block, and
 * changes nothing.
 */

/*
 * A profile's board memory is a reported capacity (the "memory-size"
 * property), not real model storage: every off-screen object is backed
 * from one fixed, profile-independent pool (ODSY_OBJ_POOL_BYTES). A
 * destination base at or beyond what a 32 MiB profile reports is a guest
 * bug against the board it was told it has, kept observable rather than
 * invented: the selection is dropped, logged once, and the board keeps
 * answering normally afterwards.
 */

/* Run presence, skip-ROM and a read of the identity part's first page. */
static void nic_read_page(QTestState *qts, uint8_t page[32])
{
    unsigned int i;

    g_assert_false(NIC_RESET(qts));         /* pulled low: the part answers */
    nic_write_byte(qts, 0xcc);              /* one part on the bus: skip ROM */
    nic_write_byte(qts, 0xf0);              /* read memory, address 0 */
    nic_write_byte(qts, 0x00);
    nic_write_byte(qts, 0x00);
    for (i = 0; i < 32; i++) {
        page[i] = nic_read_byte(qts);
    }
}

/*
 * A real one-wire bus behind the access register, not a status bit: the
 * stock firmware runs presence, selection and a memory read, and stops
 * clocking after one 32-byte page. Reading that page back is what proves
 * the register drives a bus at all.
 */
static void test_board_identity_part_answers(void)
{
    QTestState *qts = board_start("");
    uint8_t page[32];

    nic_read_page(qts, page);

    /*
     * A format byte, four spaces and the delimiter a scanning reader
     * needs before the first field name, then the record itself.
     */
    g_assert_cmphex(page[0], ==, 0x01);
    g_assert_cmphex(page[5], ==, ';');
    g_assert_cmpmem(&page[6], 20, "Name:ODY128VERSIONB;", 20);

    board_quit(qts);
}

/*
 * Each profile's identity record names its Octane board, the name hinv -mv
 * prints for it: ODY32 (a V6, 030-1403), ODY128 (a V8, 030-1404),
 * ODY32VERSIONB (a V10, 030-1655) and ODY128VERSIONB (a V12, 030-1611).
 * An explicit nic-record still wins.
 */
static void test_profile_names_its_board(void)
{
    static const struct {
        const char *extra;
        const char *record;
    } cases[] = {
        { " -global sgi-odyssey.product=v12", "Name:ODY128VERSIONB;" },
        { " -global sgi-odyssey.product=v10", "Name:ODY32VERSIONB;" },
        { " -global sgi-odyssey.product=v8", "Name:ODY128;" },
        { " -global sgi-odyssey.product=v6", "Name:ODY32;" },
        { " -global sgi-odyssey.product=v6"
          " -global sgi-odyssey.nic-record=Name:TEST", "Name:TEST;" },
    };

    for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        QTestState *qts = board_start(cases[i].extra);
        size_t length = strlen(cases[i].record);
        uint8_t page[32];

        nic_read_page(qts, page);
        g_assert_cmpmem(&page[6], length, cases[i].record, length);
        board_quit(qts);
    }
}

/*
 * The flag, enable and acknowledge trio, and the rule that an enable on
 * its own raises nothing unless a source is already pending. There is no
 * sysbus IRQ line to intercept any more: a transition sends a crosstalk
 * interrupt-packet to the routed destination with the flag source's vector
 * (test_interrupt_packet_composition and
 * test_interrupt_packet_reaches_bedrock_pending below pin that packet's
 * shape and delivery), and x-test-last-interrupt-value's
 * ODSY_HUB_INT_MODIFY_SET bit is this test's stand-in for "asserted".
 */
static void test_interrupt_registers(void)
{
    QTestState *qts = board_start("");

    /* A destination programmed once, as real firmware would before enabling. */
    flag_dest_program(qts);

    /* The empty FIFO leaves the low-water interrupt pending out of reset. */
    g_assert_cmphex(reg_read(qts, ODSY_INTR_FLAGS), ==,
                    ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_ENABLE_SET), ==, 0);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value") &
                    ODSY_HUB_INT_MODIFY_SET, ==, 0);

    /* Enabling the sources asserts, since low water is already pending. */
    reg_write(qts, ODSY_INTR_ENABLE_SET, 0xffffffff);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_ENABLE_SET), ==, 0xffffffff);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value") &
                    ODSY_HUB_INT_MODIFY_SET, ==, ODSY_HUB_INT_MODIFY_SET);

    /* Write-1-to-clear over the flags, and nothing readable behind it. */
    reg_write(qts, ODSY_INTR_CLEAR, 0xffffffff);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_FLAGS), ==, 0);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_CLEAR), ==, 0);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value") &
                    ODSY_HUB_INT_MODIFY_SET, ==, 0);
    /* Clearing flags leaves the enable mask alone. */
    g_assert_cmphex(reg_read(qts, ODSY_INTR_ENABLE_SET), ==, 0xffffffff);

    /* The software-sync pair: a token written, then read back. */
    reg_write(qts, ODSY_SW_TOKEN, 0x5a5a5a5a);
    g_assert_cmphex(reg_read(qts, ODSY_SW_TOKEN), ==, 0x5a5a5a5a);

    board_quit(qts);
}

/*
 * The enable mask's two halves, the way the driver drives them: 0x1034 sets
 * the bits written and reads back the whole mask, 0x103c clears the bits
 * written. The kernel driver's interrupt setup writes its mask to 0x1034,
 * the kernel driver's FIFO high-water handler adds the low-water bit there,
 * the kernel driver's FIFO low-water handler removes it through 0x103c, and
 * the kernel driver's interrupt shutdown clears everything with all ones.
 * The level follows flags & enable through each step; clearing an enable
 * bit leaves its flag pending.
 */
static void test_interrupt_enable_set_and_clear(void)
{
    QTestState *qts = board_start("");

    flag_dest_program(qts);

    /* The driver's initial mask leaves low water off: no level. */
    reg_write(qts, ODSY_INTR_ENABLE_SET, ODSY_INTR_INIT_MASK);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_ENABLE_SET), ==,
                    ODSY_INTR_INIT_MASK);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value") &
                    ODSY_HUB_INT_MODIFY_SET, ==, 0);

    /* The high-water path adds one bit; the rest of the mask stays. */
    reg_write(qts, ODSY_INTR_ENABLE_SET, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_ENABLE_SET), ==,
                    ODSY_INTR_INIT_MASK | ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR | ODSY_HUB_INT_MODIFY_SET);

    /* The low-water handler removes it: the level drops, the flag stays. */
    reg_write(qts, ODSY_INTR_ENABLE_CLEAR, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_ENABLE_SET), ==,
                    ODSY_INTR_INIT_MASK);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_FLAGS) &
                    ODSY_INTR_FIFO_LOW_WATER, ==, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR);

    /* Disabling with all ones empties the mask. */
    reg_write(qts, ODSY_INTR_ENABLE_SET, ODSY_INTR_FIFO_LOW_WATER);
    reg_write(qts, ODSY_INTR_ENABLE_CLEAR, 0xffffffff);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_ENABLE_SET), ==, 0);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR);

    board_quit(qts);
}

/*
 * The flag handler's acknowledge: it writes the mask it dispatched on to
 * 0x101c, which clears those flags and nothing else. The kernel driver's
 * DMA submission writes 0x800 before a transfer, which clears a flag the
 * model never raises, so it changes nothing.
 */
static void test_interrupt_clear_acknowledges_flags(void)
{
    QTestState *qts = board_start("");

    flag_dest_program(qts);
    reg_write(qts, ODSY_INTR_ENABLE_SET, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR | ODSY_HUB_INT_MODIFY_SET);

    reg_write(qts, ODSY_INTR_CLEAR, ODSY_INTR_DMA_DONE);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_FLAGS), ==,
                    ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR | ODSY_HUB_INT_MODIFY_SET);

    reg_write(qts, ODSY_INTR_CLEAR, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_FLAGS), ==, 0);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_ENABLE_SET), ==,
                    ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR);

    board_quit(qts);
}

/*
 * The driver writes the flags register itself: the kernel driver's FIFO
 * high-water handler, finding the FIFO already below low water, stores
 * 0x200 before enabling that source, and a diagnostic clears bit 11 by
 * writing back the flags it read without it. The model chooses a
 * replacing write (inferred; set-only is the competing reading), so a
 * write raises the flags it carries and drops those it does not, and the
 * interrupt follows.
 */
static void test_interrupt_flags_take_written_value(void)
{
    QTestState *qts = board_start("");

    flag_dest_program(qts);
    reg_write(qts, ODSY_INTR_ENABLE_SET, ODSY_INTR_FIFO_LOW_WATER);
    reg_write(qts, ODSY_INTR_CLEAR, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR);

    reg_write(qts, ODSY_INTR_FLAGS, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_FLAGS), ==,
                    ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR | ODSY_HUB_INT_MODIFY_SET);

    /* A write without the low-water bit drops it, as set-only would not. */
    reg_write(qts, ODSY_INTR_FLAGS, ODSY_INTR_DMA_DONE);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_FLAGS), ==, ODSY_INTR_DMA_DONE);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR);

    reg_write(qts, ODSY_INTR_FLAGS, 0);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_FLAGS), ==, 0);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR);

    board_quit(qts);
}

/*
 * Low water where the driver has disabled it. A submission that does not
 * wait never lifts the FIFO to its low-water mark, so it raises nothing.
 * The driver's high-water path, finding the FIFO already below low water,
 * sets the flag itself through the flags register: that latches it with
 * no interrupt until the path enables the source, which asserts at once.
 */
static void test_lowater_not_raised_while_disabled(void)
{
    QTestState *qts = board_start("");

    flag_dest_program(qts);
    reg_write(qts, ODSY_INTR_ENABLE_SET,
              ODSY_INTR_INIT_MASK | ODSY_INTR_FIFO_LOW_WATER);

    /*
     * The kernel driver's FIFO low-water handler, then the flag handler's
     * common clear.
     */
    reg_write(qts, ODSY_INTR_ENABLE_CLEAR, ODSY_INTR_FIFO_LOW_WATER);
    reg_write(qts, ODSY_INTR_CLEAR, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR);

    qtest_writel(qts, WIDGET + ODSY_CMD_FIFO, 0x00010046);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_FLAGS) &
                    ODSY_INTR_FIFO_LOW_WATER, ==, 0);
    g_assert_cmphex(reg_read(qts, ODSY_STATUS0) & 0x20000, ==, 0x20000);
    reg_write(qts, ODSY_INTR_FLAGS, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR);

    reg_write(qts, ODSY_INTR_ENABLE_SET, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR | ODSY_HUB_INT_MODIFY_SET);

    board_quit(qts);
}

/*
 * The board status register the kernel's periodic gfx-credits check reads
 * (odsy status0, 0x1064). This model's command FIFO drains synchronously, so
 * it always reports enabled, empty and below the low-water mark. Reading a
 * clear low-water or enabled bit here — as the unmodeled default did,
 * answering zero — makes the driver log a graphics error for board 0 and
 * take its board-reset recovery path.
 */
static void test_board_status_reports_fifo_ready(void)
{
    QTestState *qts = board_start("");

    /* The FIFO-enabled, low-water and empty bits. */
    g_assert_cmphex(reg_read(qts, ODSY_STATUS0), ==, 0x10030000);

    board_quit(qts);
}

/*
 * The command-FIFO low-water interrupt the driver waits on to replenish its
 * graphics credits. The empty FIFO leaves it pending out of reset, so enabling
 * the source asserts at once; acknowledging clears it; and a later command
 * submission that does not wait leaves it clear, since the FIFO never rose
 * to its low-water mark. Without the reset-pending latch
 * the kernel's post-reset watchdog never sees it and gives up starting Xsgi.
 * There is no sysbus IRQ line any more (see test_interrupt_registers above):
 * this pins the same edges through the packet value's set bit instead.
 */
static void test_command_fifo_lowater_interrupt(void)
{
    QTestState *qts = board_start("");

    flag_dest_program(qts);

    /* Pending out of reset (empty FIFO): enabling the source asserts. */
    reg_write(qts, ODSY_INTR_ENABLE_SET, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_FLAGS) &
                    ODSY_INTR_FIFO_LOW_WATER, ==, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR | ODSY_HUB_INT_MODIFY_SET);

    /* Clearing the flag drops the level and sends the clearing packet. */
    reg_write(qts, ODSY_INTR_CLEAR, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_FLAGS) &
                    ODSY_INTR_FIFO_LOW_WATER, ==, 0);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR);

    /* A command submission that does not wait raises nothing. */
    qtest_writel(qts, WIDGET + ODSY_CMD_FIFO, 0x00010046);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_FLAGS) &
                    ODSY_INTR_FIFO_LOW_WATER, ==, 0);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR);

    board_quit(qts);
}

/*
 * A reset lowers the flag level with the flags and enables, quietly: the
 * destination is reset too, so there is nowhere to send a clearing packet,
 * and the reset must not try to (it used to, and logged a guest error for
 * the missing destination). The next edge after it is a rising one and
 * sends its set packet; a different flag vector after the reset tells that
 * packet from the one before.
 */
static void test_reset_clears_flag_level(void)
{
    g_autofree char *log_path = NULL;
    g_autoptr(GError) error = NULL;
    g_autofree char *log = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    QTestState *qts;
    int fd;

    fd = g_file_open_tmp("sn1-odyssey-reset-level-XXXXXX.log", &log_path,
                         &error);
    g_assert_no_error(error);
    g_assert_cmpint(close(fd), ==, 0);
    quoted = g_shell_quote(log_path);
    extra = g_strdup_printf(" -d guest_errors -D %s", quoted);
    qts = board_start(extra);

    flag_dest_program(qts);
    reg_write(qts, ODSY_INTR_ENABLE_SET, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR | ODSY_HUB_INT_MODIFY_SET);

    qtest_system_reset(qts);
    flag_dest_program(qts);
    reg_write(qts, ODSY_ROUTE_VECTORS,
              (ODSY_TEST_ROUTE_VECTORS & ~0xffu) | (ODSY_TEST_VECTOR + 1));
    reg_write(qts, ODSY_INTR_ENABLE_SET, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    (ODSY_TEST_VECTOR + 1) | ODSY_HUB_INT_MODIFY_SET);
    board_quit(qts);

    g_assert_true(g_file_get_contents(log_path, &log, NULL, &error));
    g_assert_no_error(error);
    g_assert_null(strstr(log, "no destination programmed"));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

/*
 * Part A's own proof: the packet an edge composes decodes int_dest_upper's
 * vector field and int_dest_lower/int_dest_upper's address exactly as
 * hw/misc/sgi-mgras.c's own fabric contract does, and nothing is sent before
 * an edge or with no destination programmed.
 */
static void test_interrupt_packet_composition(void)
{
    QTestState *qts = board_start("");

    /*
     * No destination programmed: the rising edge from enabling the
     * already-pending low-water flag logs a guest error and sends nothing.
     * interrupt_asserted still latches, so the next edge is the falling one.
     */
    reg_write(qts, ODSY_INTR_ENABLE_SET, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-addr"), ==,
                    0);

    /*
     * The crosstalk error destination reads back and carries nothing; the
     * routed destination alone sends nothing without a new edge.
     */
    reg_write(qts, ODSY_INT_DEST_UPPER, ODSY_TEST_INT_DEST_UPPER);
    reg_write(qts, ODSY_INT_DEST_LOWER, ODSY_TEST_INT_DEST_LOWER);
    g_assert_cmphex(reg_read(qts, ODSY_INT_DEST_UPPER), ==,
                    ODSY_TEST_INT_DEST_UPPER);
    g_assert_cmphex(reg_read(qts, ODSY_INT_DEST_LOWER), ==,
                    ODSY_TEST_INT_DEST_LOWER);
    flag_dest_program(qts);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-addr"), ==,
                    0);

    /*
     * Acknowledging the still-pending flag is now the falling edge (flags
     * still read the low-water bit; nothing has drained it yet): it finds
     * the destination just programmed and composes its address, clearing
     * the vector's own bit.
     */
    reg_write(qts, ODSY_INTR_CLEAR, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-addr"), ==,
                    ODSY_TEST_PACKET_FABRIC_ADDRESS);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR);

    /* The flag set again readdresses the same destination, setting it. */
    reg_write(qts, ODSY_INTR_FLAGS, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-addr"), ==,
                    ODSY_TEST_PACKET_FABRIC_ADDRESS);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_VECTOR | ODSY_HUB_INT_MODIFY_SET);

    board_quit(qts);
}

/*
 * Part B's own proof: the packet a real edge sends does not just look right
 * from the board's own introspection above -- it lands on a real Bedrock's
 * own Processor Interface pending state, at the offset ii_inbound_register()
 * (hw/misc/sgi-bedrock-io.c) decodes it to, reached only because the machine
 * links this board through the XBridge packet fabric to host port 0xa.
 * Both the prefixed carrier address and the pending register are checked,
 * so introspection alone cannot hide a misrouted packet.
 */
static void test_interrupt_packet_reaches_bedrock_pending(void)
{
    QTestState *qts = board_start("");

    flag_dest_program(qts);

    g_assert_cmphex(qtest_readq(qts, BEDROCK_NODE0 + PI_PENDING_0) &
                    (UINT64_C(1) << ODSY_TEST_VECTOR), ==, 0);

    /* The rising edge's packet sets the vector's own bit at the real Bedrock. */
    reg_write(qts, ODSY_INTR_ENABLE_SET, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-addr"), ==,
                    ODSY_TEST_PACKET_FABRIC_ADDRESS);
    g_assert_cmphex(qtest_readq(qts, BEDROCK_NODE0 + PI_PENDING_0) &
                    (UINT64_C(1) << ODSY_TEST_VECTOR), ==,
                    UINT64_C(1) << ODSY_TEST_VECTOR);

    /* The falling edge's packet clears the same bit. */
    reg_write(qts, ODSY_INTR_CLEAR, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(qtest_readq(qts, BEDROCK_NODE0 + PI_PENDING_0) &
                    (UINT64_C(1) << ODSY_TEST_VECTOR), ==, 0);

    board_quit(qts);
}

/*
 * The kernel driver gives the routed table's low byte to its flag handler,
 * which runs its low-water handler, and the crosstalk error destination to
 * its crosstalk error handler, which reads only the widget status's error
 * bits and otherwise reports an unknown interrupt. So low water goes
 * through the routed destination with the flag vector, not the error
 * destination.
 */
static void test_flag_interrupt_uses_routed_vector(void)
{
    QTestState *qts = board_start("");

    reg_write(qts, ODSY_INT_DEST_UPPER, ODSY_TEST_INT_DEST_UPPER);
    reg_write(qts, ODSY_INT_DEST_LOWER, ODSY_TEST_INT_DEST_LOWER);
    reg_write(qts, ODSY_ROUTE_DEST_UPPER, ODSY_TEST_ROUTE_DEST_UPPER);
    reg_write(qts, ODSY_ROUTE_DEST_LOWER, ODSY_TEST_ROUTE_DEST_LOWER);
    reg_write(qts, ODSY_ROUTE_VECTORS, (ODSY_TEST_ROUTE_VECTORS & ~0xffu) | 4);

    reg_write(qts, ODSY_INTR_ENABLE_SET, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    4 | ODSY_HUB_INT_MODIFY_SET);
    reg_write(qts, ODSY_INTR_CLEAR, ODSY_INTR_FIFO_LOW_WATER);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    4);

    board_quit(qts);
}

/*
 * At flow-control attach the kernel stores the interrupt target shifted
 * left 17, the HEART credit target number shifted left 12 and 0xc8 to
 * 0x1074, then rewrites the credit field from its kept copy. The model
 * stores the word and reads it back, a model choice since the kernel never
 * reads it; the targets change neither the FIFO status nor the low-water
 * mark, and 0x1070 keeps its own reset value.
 */

/*
 * The statistics region: the kernel writes a 16 KB buffer's physical
 * address to 0x401c (bits 47:32) and 0x4024 (bits 31:0), 0x402c =
 * 0x88000000 with the request's fields, and zeros when it frees the buffer.
 * The model stores them, reports the first setting once, and writes nothing
 * into the buffer, since what the board writes there is unknown.
 */

/*
 * The registers the stock IP35 BaseIO PROM's graphics diagnostic reads
 * before it will print a passing board version, SDRAM size and bank count:
 * the crosstalk request timeout and the six
 * "Buzz registers" the diagnostic exercises with a walking-ones/walking-
 * zero-complement self-test whose exact pass criterion is not established
 * by any available source. Plain read/write storage is enough for that
 * self-test to pass without inventing a bit layout the evidence does not
 * resolve.
 */
static void test_baseio_prom_diagnostic_registers(void)
{
    QTestState *qts = board_start("");

    g_assert_cmphex(reg_read(qts, ODSY_XT_REQ_TIMEOUT), ==,
                     XT_REQ_TIMEOUT_RESET);
    g_assert_cmphex(reg_read(qts, ODSY_FLCTL_CONFIG), ==, FLCTL_CONFIG_RESET);
    g_assert_cmphex(reg_read(qts, ODSY_BUZZ_1), ==, 0);
    g_assert_cmphex(reg_read(qts, ODSY_BUZZ_2), ==, 0);
    g_assert_cmphex(reg_read(qts, ODSY_BUZZ_3), ==, 0);
    g_assert_cmphex(reg_read(qts, ODSY_BUZZ_4), ==, 0);
    g_assert_cmphex(reg_read(qts, ODSY_BUZZ_5), ==, 0);
    g_assert_cmphex(reg_read(qts, ODSY_BUZZ_6), ==, 0);

    /* Walking ones, then each register's own read/write roundtrip. */
    reg_write(qts, ODSY_XT_REQ_TIMEOUT, 0xaaaaaaaa);
    g_assert_cmphex(reg_read(qts, ODSY_XT_REQ_TIMEOUT), ==, 0xaaaaaaaa);
    reg_write(qts, ODSY_FLCTL_CONFIG, 0x55555555);
    g_assert_cmphex(reg_read(qts, ODSY_FLCTL_CONFIG), ==, 0x55555555);
    reg_write(qts, ODSY_BUZZ_1, 0xaaaaaaaa);
    g_assert_cmphex(reg_read(qts, ODSY_BUZZ_1), ==, 0xaaaaaaaa);
    reg_write(qts, ODSY_BUZZ_2, 0x55555555);
    g_assert_cmphex(reg_read(qts, ODSY_BUZZ_2), ==, 0x55555555);
    reg_write(qts, ODSY_BUZZ_3, 0xaaaaaaaa);
    g_assert_cmphex(reg_read(qts, ODSY_BUZZ_3), ==, 0xaaaaaaaa);
    reg_write(qts, ODSY_BUZZ_4, 0x55555555);
    g_assert_cmphex(reg_read(qts, ODSY_BUZZ_4), ==, 0x55555555);
    reg_write(qts, ODSY_BUZZ_5, 0xaaaaaaaa);
    g_assert_cmphex(reg_read(qts, ODSY_BUZZ_5), ==, 0xaaaaaaaa);
    reg_write(qts, ODSY_BUZZ_6, 0x55555555);
    g_assert_cmphex(reg_read(qts, ODSY_BUZZ_6), ==, 0x55555555);

    board_quit(qts);
}

/* How many times @needle occurs in @haystack, without overlapping. */

/*
 * Everything past the modeled ladder -- the indirect write port, the display
 * back end, and the command FIFO's read side (it is write-only,
 * hw/misc/sgi-odyssey.c) -- reads zero, swallows writes and says so once per
 * offset in the log. The command FIFO's write side now recognizes the
 * fill/copy/glyph grammar (the dedicated command-FIFO tests below), so this
 * pins its two remaining unmodeled paths instead: a store width the FIFO does
 * not accept (it takes 32-bit and 64-bit only), and a command word that
 * shape-matches nothing the grammar recognizes.
 */

/*
 * The command-FIFO self-test. The kernel driver's command-FIFO
 * initialisation pushes a nine-word preamble all through the command FIFO
 * -- three 4-byte words, five 8-byte words, one 4-byte word -- waits 2 ms,
 * then reads 0x201594 and requires 0x003d0046 (the value a real V12
 * answers); both graphics init paths retry six times and give up
 * otherwise, so the whole bring-up depends on it. Before the preamble the
 * read-back is zero.
 */
static void test_command_fifo_selftest(void)
{
    QTestState *qts = board_start("");

    g_assert_cmphex(reg_read(qts, ODSY_CFIFO_SELFTEST), ==, 0);

    cmd_push(qts, 0x00010854);
    cmd_push(qts, 0x00000000);
    cmd_push(qts, 0x0fffffff);
    cmd_push64(qts, 0x000006b0, 0x00000000);
    cmd_push64(qts, 0x000006b1, 0x00000100);
    cmd_push64(qts, 0x000006b3, 0x00005e50);
    cmd_push64(qts, 0x000006b2, 0x00007dc0);
    cmd_push64(qts, 0x000007b5, 0x00000001);
    cmd_push(qts, 0x00010046);

    g_assert_cmphex(reg_read(qts, ODSY_CFIFO_SELFTEST), ==, 0x003d0046);

    board_quit(qts);
}

/*
 * The five set-up doublewords carry a register in the high word and its
 * value in the low word. The values are established and their roles are
 * not. The model stores them, reports none as an unmodeled command word,
 * and keeps its own low-water threshold.
 */

/*
 * The kernels write the doubleword 0x7f0 = 10^9 after the set-up; its unit
 * and meaning are unknown. The model stores it, runs no timer, reports no
 * unmodeled command word, states the stored value once without giving it a
 * role, and the stream stays aligned behind it.
 */

/*
 * Classes 0x20 to 0x35 in the program word shape (bits 31:24 the register,
 * bit 15 set, the value in bits 9:0 and bit 23). The kernel writes
 * 0x26 = 0x7f and 0x2e = 0x380 at set-up, the GL library 0x22 to 0x25 as
 * its context default; the values are established and the roles of 0x26
 * and 0x2e are not. None of them is a command the model fails to
 * recognise, and the stream stays aligned after them.
 */
static void test_command_fifo_sequencer_registers(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *log_path = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    g_autofree char *log = NULL;
    const uint32_t unhandled[] = {
        0x20, 0x21, 0x24, 0x26, 0x2b, 0x2d, 0x2e, 0x2f, 0x30, 0x34,
    };
    QTestState *qts;
    int fd;

    fd = g_file_open_tmp("sn1-odyssey-seq-XXXXXX.log", &log_path, &error);
    g_assert_no_error(error);
    g_assert_cmpint(close(fd), ==, 0);
    quoted = g_shell_quote(log_path);
    extra = g_strdup_printf(" -d unimp -D %s", quoted);
    qts = board_start(extra);

    cmd_push(qts, 0x2600807f);
    cmd_push(qts, 0x2e008380);
    for (unsigned i = 0; i < ARRAY_SIZE(unhandled); i++) {
        cmd_push(qts, unhandled[i] << 24 | 0x00808000 | i);
    }
    board_quit(qts);

    g_assert_true(g_file_get_contents(log_path, &log, NULL, &error));
    g_assert_no_error(error);
    g_assert_null(strstr(log, "command FIFO word"));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

static void test_reset_restores_the_documented_values(void)
{
    QTestState *qts = board_start("");

    reg_write(qts, ODSY_CONTROL, 0xdeadbeef);
    reg_write(qts, ODSY_INTR_ENABLE_SET, 0xffffffff);
    reg_write(qts, ODSY_SW_TOKEN, 0x12345678);
    reg_write(qts, ODSY_NIC, NIC_PULSE(520) | NIC_SAMPLE(65));
    reg_write(qts, ODSY_XT_REQ_TIMEOUT, 0xdeadbeef);
    reg_write(qts, ODSY_FLCTL_CONFIG, 0xdeadbeef);
    reg_write(qts, ODSY_BUZZ_1, 0xdeadbeef);
    reg_write(qts, ODSY_BUZZ_6, 0xdeadbeef);

    qtest_system_reset(qts);

    g_assert_cmphex(reg_read(qts, ODSY_CONTROL), ==, SLOT);
    g_assert_cmphex(reg_read(qts, ODSY_INTR_ENABLE_SET), ==, 0);
    g_assert_cmphex(reg_read(qts, ODSY_SW_TOKEN), ==, 0);
    g_assert_cmphex(reg_read(qts, ODSY_NIC), ==, 0);
    g_assert_cmphex(reg_read(qts, ODSY_XT_REQ_TIMEOUT), ==,
                     XT_REQ_TIMEOUT_RESET);
    g_assert_cmphex(reg_read(qts, ODSY_FLCTL_CONFIG), ==, FLCTL_CONFIG_RESET);
    g_assert_cmphex(reg_read(qts, ODSY_BUZZ_1), ==, 0);
    g_assert_cmphex(reg_read(qts, ODSY_BUZZ_6), ==, 0);
    /* Reset does not disturb what the properties compose. */
    g_assert_cmphex(reg_read(qts, ODSY_IDENTITY), ==, IDENTITY_DEFAULT);
    g_assert_cmphex(reg_read(qts, ODSY_MEMORY_CONFIG), ==, 0xa1000000);

    board_quit(qts);
}

/*
 * The kernel driver's I2C PLL register write (opt, register 2, value 0x34)
 * against device 0x1f, from the note's register-contract test. No
 * downstream device is modeled, so every acknowledge reads low and DONE
 * follows the last non-zero command word rather than a real transfer's
 * completion.
 */
static void test_i2c_opt_port_pll_register_write(void)
{
    QTestState *qts = board_start("");

    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00004000);
    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00000000);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_CMD), ==, 0x00000000);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400000);

    /* Address byte 0x3e = 0x1f << 1, write. */
    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x0000133e);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);

    /* Register number 2. */
    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00001202);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);

    /* The value 0x34. */
    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00001234);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);

    /* Bus release. */
    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00001834);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);

    board_quit(qts);
}

/*
 * The kernel driver's I2C DDC register read (opt, register 5, &v) against
 * device 0x1f, from the note's register-contract test. Step 15 is the
 * command-register readback the driver composes its receive command from;
 * get that wrong and the driver's next push is garbage. The received byte
 * itself is always zero: no downstream device answers, so *v comes back 0
 * rather than a real register value.
 */
static void test_i2c_opt_port_ddc_register_read(void)
{
    QTestState *qts = board_start("");

    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00004000);
    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00000000);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_CMD), ==, 0x00000000);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400000);

    /* Address byte 0x3f, read. */
    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x0000133f);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);

    /* Register number 5. */
    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00001205);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_CMD), ==, 0x00001205);

    /* Receive, answer with a no-acknowledge. */
    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00000605);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS), ==, 0x00400200);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS) & 0xff, ==, 0x00);

    /* Bus release, no wait follows. */
    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00000a05);

    board_quit(qts);
}

/*
 * The kernel driver's I2C engine reset polls bits 13:10 of the status word
 * until it reads 0 or 0xa. This model never asserts that field, so the poll
 * a real driver runs must terminate on its very first read, after any
 * command and across a system reset.
 */
static void test_i2c_reset_state_poll_terminates(void)
{
    QTestState *qts = board_start("");
    uint32_t state;

    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00001234);
    state = (reg_read(qts, ODSY_I2C_OPT_STATUS) & ODSY_I2C_STATE_MASK)
            >> ODSY_I2C_STATE_SHIFT;
    g_assert_true(state == 0 || state == 0xa);

    qtest_system_reset(qts);
    state = (reg_read(qts, ODSY_I2C_OPT_STATUS) & ODSY_I2C_STATE_MASK)
            >> ODSY_I2C_STATE_SHIFT;
    g_assert_true(state == 0 || state == 0xa);

    board_quit(qts);
}

#define DM5_BOX_PATH BOARD "/dm5-box/vbob"
#define DM5_ARGS " -global sgi-odyssey.dm5=on"

static char *dm5_box_str(QTestState *qts, const char *property)
{
    QDict *resp = qtest_qmp(qts,
        "{'execute': 'qom-get', 'arguments': {'path': %s, "
        "'property': %s}}", DM5_BOX_PATH, property);
    char *value;

    g_assert_true(qdict_haskey(resp, "return"));
    value = g_strdup(qdict_get_str(resp, "return"));
    qobject_unref(resp);
    return value;
}

static uint64_t dm5_box_uint(QTestState *qts, const char *property)
{
    QDict *resp = qtest_qmp(qts,
        "{'execute': 'qom-get', 'arguments': {'path': %s, "
        "'property': %s}}", DM5_BOX_PATH, property);
    uint64_t value;

    g_assert_true(qdict_haskey(resp, "return"));
    value = qdict_get_int(resp, "return");
    qobject_unref(resp);
    return value;
}

/*
 * The option port's words to the breakout box address, 0xee, reach the box
 * as a message and nothing else does: a word for the clock part at 0x26 and
 * the main port's words never do.
 */
static void test_dm5_option_port_reaches_the_breakout_box(void)
{
    static const uint8_t message[] = { 0x04, 0x01, 0xa4, 0x01, 0x07 };
    QTestState *qts = board_start(DM5_ARGS);
    g_autofree char *last = NULL;

    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x000013ee);
    for (int i = 0; i < ARRAY_SIZE(message); i++) {
        i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00001200 | message[i]);
    }
    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00000a00);
    g_assert_cmpuint(dm5_box_uint(qts, "messages"), ==, 1);
    g_assert_cmpuint(dm5_box_uint(qts, "malformed"), ==, 0);
    last = dm5_box_str(qts, "last-message");
    g_assert_cmpstr(last, ==, "a4 01 01 07");

    /* The clock part's address, then the box's address on the main port. */
    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00001326);
    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00001204);
    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00000a00);
    i2c_push(qts, ODSY_I2C_MAIN_SELECTOR, 0x000013ee);
    for (int i = 0; i < ARRAY_SIZE(message); i++) {
        i2c_push(qts, ODSY_I2C_MAIN_SELECTOR, 0x00001200 | message[i]);
    }
    i2c_push(qts, ODSY_I2C_MAIN_SELECTOR, 0x00000a00);
    g_assert_cmpuint(dm5_box_uint(qts, "messages"), ==, 1);

    board_quit(qts);
}

/*
 * A read from 0xef: the box has no reply to give, so the byte clocked in is
 * zero and the read is counted (the page lists the reply as unspecified).
 */
static void test_dm5_read_from_the_box_returns_no_data(void)
{
    QTestState *qts = board_start(DM5_ARGS);

    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x000013ef);
    i2c_push(qts, ODSY_I2C_OPT_SELECTOR, 0x00000e00);
    g_assert_cmphex(reg_read(qts, ODSY_I2C_OPT_STATUS) & 0xff, ==, 0);
    g_assert_cmpuint(dm5_box_uint(qts, "reply-reads"), ==, 1);
    g_assert_cmpuint(dm5_box_uint(qts, "messages"), ==, 0);

    board_quit(qts);
}

/* A board that is not a V12 cannot carry the option. */
static void test_dm5_needs_a_v12(void)
{
    if (g_test_subprocess()) {
        qtest_quit(board_launch(DM5_ARGS " -global sgi-odyssey.product=v10"));
        return;
    }
    g_test_trap_subprocess(NULL, 0, 0);
    g_test_trap_assert_failed();
    g_test_trap_assert_stderr("*dm5 needs a V12*");
}

/*
 * Starts with 0xaa or 0xab set status bit 8 on both ports; 0x26 and a data
 * byte of 0xaa without a start still acknowledge.
 */
static void test_compositor_address_bytes_are_refused(void)
{
    static const struct {
        uint32_t selector;
        uint64_t cmd;
        uint64_t status;
    } ports[] = {
        { ODSY_I2C_MAIN_SELECTOR, ODSY_I2C_MAIN_CMD, ODSY_I2C_MAIN_STATUS },
        { ODSY_I2C_OPT_SELECTOR, ODSY_I2C_OPT_CMD, ODSY_I2C_OPT_STATUS },
    };
    QTestState *qts = board_start("");

    for (int i = 0; i < ARRAY_SIZE(ports); i++) {
        /* Start with address byte 0xaa (write) and 0xab (read). */
        i2c_push(qts, ports[i].selector, 0x000013aa);
        g_assert_cmphex(reg_read(qts, ports[i].status), ==, 0x00400300);
        i2c_push(qts, ports[i].selector, 0x000013ab);
        g_assert_cmphex(reg_read(qts, ports[i].status), ==, 0x00400300);
        g_assert_cmphex(reg_read(qts, ports[i].cmd), ==, 0x000013ab);

        /* Clock part at 0x26: acknowledged. */
        i2c_push(qts, ports[i].selector, 0x00001326);
        g_assert_cmphex(reg_read(qts, ports[i].status), ==, 0x00400200);

        /* A data byte of 0xaa, no start: not an address byte. */
        i2c_push(qts, ports[i].selector, 0x000012aa);
        g_assert_cmphex(reg_read(qts, ports[i].status), ==, 0x00400200);
    }

    board_quit(qts);
}

/*
 * The test-only pixel accessor is this increment's only writer into the
 * modeled framebuffer. Pin the round trip from a raw R,G,B,A write through
 * to the host scanout: the display conversion drops the alpha byte and
 * shifts (odyssey_resolve_row(), hw/misc/sgi-odyssey.c), so a value written as
 * 0xRRGGBBAA reads back unchanged through x-test-pixel and as 0x00RRGGBB
 * through both x-test-display-pixel and a screendump.
 */

/* A back-end entry's word at offset 4 of its read-window slot. */

/*
 * The kernel's back-end loads: type 3 headers (bit 30 clear) at start-up,
 * type 7 (bit 30 set) for later mode and cursor writes, each counting the
 * 32-bit words that follow across 64-bit stores, upper half first, wherever
 * the header falls. The frame and line tables, the timing, DAC, clock and
 * scanout entries are kept and read back at offset 4 of their read-window
 * slot, which the kernel's read-modify-writes of 0x26c0, 0x2482, 0x2483 and
 * 0x2700 rely on; none of them is reported as unmodeled. 0x2701 bits 2:0
 * are the back end's version, 1.
 */

/*
 * The kernel's back-end initialisation writes the 32 main display modes
 * with only 0x004b5e00 and bits 8:0 clear defined, the rest from stack
 * words it never sets, and the 8 overlay modes with only their low byte
 * cleared. The model's choice is to reset every mode to zero and keep each
 * word as written; reset clears them again.
 */

/*
 * The display channel's active size. The kernel and the X server write the
 * selected video format's active pixels and lines to backend entries 0x2802
 * and 0x2803, with the channel origin and a zero word after them: 1280 and
 * 1024 at boot, 1280 and 720 once a V6's X server loads 1280x720_72, the
 * format gfxinfo then reports. They write zeros there while a format
 * changes. The scanout presents the latest nonzero size, kept within the
 * modeled planes, and reset returns it to 1280x1024.
 */

/*
 * Reset clears the framebuffer (odyssey_reset_hold(), hw/misc/sgi-odyssey.c)
 * along with the registers test_reset_restores_the_documented_values
 * already covers.
 */

/*
 * The x/y selector properties are bounded by SGI_ODYSSEY_WIDTH/HEIGHT
 * (include/hw/misc/sgi-odyssey.h): an out-of-range coordinate reads a
 * defined zero rather than reading out of the allocation, and a write to
 * one is rejected instead of silently discarded or corrupting a
 * neighboring row.
 */

/*
 * odyssey_fillrect(): BEGIN(QUADS), a color, four corner vertices and END,
 * closed out with the quick flush a driver always issues after one draw. The
 * command FIFO is the only path that paints outside the test-only pixel
 * accessor, so this is also the first proof that path reaches the framebuffer
 * at all.
 */
/*
 * The kernel's window-placement block, pushed on the kernel port the way the
 * kernel driver's clip-rectangle push does after every context switch: 0x841
 * with the window origin and 0x204b with the four clip rectangles, one
 * 8-byte store each. A rectangle is x0 << 12 | y0 then x1 << 12 | y1,
 * inclusive; (1, 1) .. (0, 0) is empty.
 */
#define ODSY_CMD_WINDOW_ORIGIN 0x00010841u
#define ODSY_CMD_DID_COMPARE 0x00010840u
#define ODSY_CMD_WINDOW_CLIP 0x0001204bu
#define ODSY_CLIP_WORD(x, y) (((uint32_t)(x) << 12) | (y))
#define ODSY_CLIP_EMPTY_LO 0x00001001u


/* Up to four inclusive rectangles {x0, y0, x1, y1}; the rest empty. */

/* One solid RGB QUADS fill of the half-open box [x0, x1) x [y0, y1). */


/*
 * The same fillrect sequence test_command_fifo_fillrect drives, paired
 * two words per store instead of one word per store. The command FIFO
 * accepts 64-bit stores too: each carries the next two command words, upper
 * half first (odyssey_cmd_fifo_write(), hw/misc/sgi-odyssey.c) -- an
 * approximation, since no allowed source independently establishes which half
 * is logically first. Driving the identical sequence this way must reach
 * the same framebuffer result regardless, since the parser consumes one
 * word at a time either way. Twenty-three words split unevenly across
 * eleven 64-bit stores and one trailing 32-bit store, proving the two
 * widths interleave rather than only alternating in lockstep.
 */

/*
 * odyssey_copyrect(): the screen-to-screen blit console scrolling relies
 * on. A distinct color per source pixel proves the copy is pixel-exact,
 * not just a bounding-box fill, and the untouched source proves a
 * non-overlapping copy never disturbs it.
 */

/*
 * A copy whose destination overlaps and is below its source -- the shape
 * a console-scroll relies on -- must read every row before the copy's
 * own writes reach it, the same guarantee memmove() gives overlapping
 * ranges (odyssey_copy_rect(), hw/misc/sgi-odyssey.c). Four distinct row
 * colors make a wrong iteration order (copying top-to-bottom over an
 * overlapping range, which would duplicate row 0 downward instead)
 * visible.
 */

/* A maximal copy still visits only destination pixels on the plane. */

/*
 * A screen-to-screen copy is not clipped by the window-clip rectangles:
 * IRIX 6.5.30's X server issues copies whose destinations
 * lie wholly outside the rectangles in force and expects them to land, which
 * is what moving a window relies on. Both the X server's own tail words and
 * OpenBSD's literal ones (test_command_fifo_copyrect's) must still land under
 * a clip disjoint from the destination. An ordinary fill is still clipped:
 * the fix must drop only the
 * rectangle test on the copy path, not everywhere.
 */

/*
 * ODSY_CMD_COPY_RECT_PREFIX (0x00010658) is an ordinary one-operand
 * register-select, not a blit trigger: the model used to key the whole
 * fixed-length blit state off it directly, which meant a driver command
 * that followed a copy in the real stream -- ODSY_CMD_HOST_WRITE_SELECT
 * among them -- got silently consumed as blit operands instead of parsed.
 * Pushing the prefix and its one operand, then a word this grammar does
 * not otherwise recognize, must leave the parser idle: the unrecognized
 * word is reported rather than swallowed.
 */

/*
 * The host-write/sync command (ODSY_CMD_HOST_WRITE_SELECT, register
 * 0x0a5a) the kernel driver's DMA completion wait uses: a DMA write of
 * the command's own 16-bit token into guest RAM at the host-write base
 * plus twice the command's slot number, and, only when the command's own
 * interrupt bit is set, a one-shot softsync packet through
 * ODSY_ROUTE_DEST_UPPER/_LOWER/_VECTORS -- a separate, edgeless delivery
 * from the level-based interrupt test_interrupt_packet_composition pins
 * above. That same wait's interrupt handler is the only place that polls
 * the written halfword, so a real command reaching this register needs
 * both effects to unblock the driver (its 15 s DMA wait otherwise).
 * The base and slot are a worked trace's own values. board_start() halts
 * the CPU (-S), so nothing ever runs PROM's own memory-controller setup;
 * the explicit BEDROCK_MD_MEMORY_CONFIG write below installs a bank the
 * same way tests/qtest/sn1-address-map-test.c's machine_configure_memory()
 * does, so the DMA target resolves as RAM instead of an unassigned hole.
 */
static void test_command_fifo_host_write_sync(void)
{
    QTestState *qts = board_start("");
    const uint64_t base = 0xb70000;

    qtest_writeq(qts, BEDROCK_NODE0 + BEDROCK_MD_MEMORY_CONFIG,
                 BEDROCK_MD_INSTALLED_BANKS);

    reg_write(qts, ODSY_HOST_WRITE_ADDR_UPPER, 0);
    reg_write(qts, ODSY_HOST_WRITE_ADDR_LOWER, (uint32_t)base);
    reg_write(qts, ODSY_ROUTE_DEST_UPPER, ODSY_TEST_ROUTE_DEST_UPPER);
    reg_write(qts, ODSY_ROUTE_DEST_LOWER, ODSY_TEST_ROUTE_DEST_LOWER);
    reg_write(qts, ODSY_ROUTE_VECTORS, ODSY_TEST_ROUTE_VECTORS);

    g_assert_cmphex(qtest_readw(qts, base + 4), ==, 0);

    /* Slot 2, no interrupt bit: the write lands, but nothing is sent. */
    cmd_push(qts, ODSY_CMD_HOST_WRITE_SELECT);
    cmd_push(qts, 2);
    cmd_push(qts, 0x5a00);
    g_assert_cmphex(qtest_readw(qts, base + 4), ==, 0x5a00);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-addr"), ==,
                    0);

    /* Slot 3, interrupt bit set: a second write, and the softsync packet. */
    cmd_push(qts, ODSY_CMD_HOST_WRITE_SELECT);
    cmd_push(qts, ODSY_CMD_HOST_WRITE_INTERRUPT | 3);
    cmd_push(qts, 0xa5a5);
    g_assert_cmphex(qtest_readw(qts, base + 6), ==, 0xa5a5);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-addr"), ==,
                    ODSY_TEST_PACKET_FABRIC_ADDRESS);
    g_assert_cmphex(odsy_qom_get_uint(qts, "x-test-last-interrupt-value"), ==,
                    ODSY_TEST_SOFTSYNC_VECTOR | ODSY_HUB_INT_MODIFY_SET);

    board_quit(qts);
}

/*
 * The way the kernel driver's DMA descriptor builder packs one 24-bit
 * half of a DMA table address: bits 16:0 stay, bits 23:17 move to 29:23.
 */
static uint32_t dma_pack_half(uint64_t half)
{
    return (half & 0x1ffff) | ((half & 0xfe0000) << 6);
}

/*
 * Push a two-doubleword DMA descriptor the way the driver builds it: the
 * opcode over the packed high half of the table address, then the packed low
 * half over a zero word.
 */
static void dma_descriptor(QTestState *qts, uint32_t opcode, uint64_t table)
{
    cmd_push64(qts, opcode, dma_pack_half(table >> 24));
    cmd_push64(qts, dma_pack_half(table & 0xffffff), 0);
}

/*
 * The page-table pixel DMA engine (hw/misc/sgi-odyssey.c). Lay a
 * scatter-gather buffer and its translation table in guest RAM, push a 0xe01
 * descriptor, and check the whole buffer lands, across the page boundary,
 * in the off-screen object the header's word 0 names, 16 texels a row. The
 * table address is packed as the driver packs it; the addresses here have
 * bits 23:17 set, which the packing moves, and the second table sits above
 * 16 MiB, so the high half is non-zero too. The first entry starts part-way
 * into its page, as the driver's tables for a buffer that is not
 * page-aligned do. The descriptor writes no fence (the driver follows it
 * with a 0x0a5a host-write for that) and raises the DMA-done interrupt. Then
 * a descriptor whose entries disagree with its header fails without landing
 * anything.
 *
 * board_start() halts the CPU (-S), so the explicit BEDROCK_MD_MEMORY_CONFIG
 * write installs a bank the same way test_command_fifo_host_write_sync does, so
 * the table, the buffer pages and the fence slot all resolve as RAM.
 */
/*
 * A DMA header naming a 16-pixel-wide RGBA8 object at ODSY_DMA_TEST_OBJECT:
 * origin (0, 0), rows rows of 64 bytes, 4 bytes a pixel (code 1 in bits
 * 18:16), source format 0x4b, and the DMA-done request when irq is set.
 */
#define ODSY_DMA_TEST_OBJECT 0x0016a800u


/* Word i of the test object, 16 texels a row. */


/*
 * One kick names one 128-byte work-list entry: the 32-byte header and up to
 * 12 page pairs, with no terminator when all twelve are used; the next
 * entry's words follow at once. Twelve one-row pairs fill this entry, and
 * the 2 KiB after it are nonzero, as a following entry's header and pairs
 * would be. The transfer takes exactly the twelve rows.
 */


/*
 * A DMA into the colour buffer: lay a table whose header names the buffer the
 * X server's 0x1017 block named, its rectangle, row length, row gap and pixel
 * size, and check the pixels land where the header says. Word 7 carries the
 * interrupt request.
 */

/*
 * A clipped pixel transfer arrives as several operations: block 0x258
 * (word 0x0658, operand 0x00120000) ahead of each, one entry per chunk
 * whose header carries that chunk's rows, the interrupt request on the
 * last chunk only, and a 0x0a5a tag write-back after the last. Each chunk
 * draws its own rows. A failed operation's drain, block 0x044 with operand
 * 0 and then 0x0a5a with operand 0xd0a, is accepted and writes its tag.
 */


/*
 * The double-buffered swap (hw/misc/sgi-odyssey.c). The driver issues a swap
 * by writing ODSY_SWAP_ARM, a per-window toggle mask, and then waits for its
 * vertical-retrace ISR, which completes window w's swap only when bit w of
 * ODSY_DISPLAYED_BUFFER shows the buffer it asked for. The ISR is bound to
 * byte 23:16 of ODSY_ROUTE_VECTORS; the top byte belongs to the softsync ISR.
 *
 * board_start() halts the CPU (-S), which pauses QEMU_CLOCK_VIRTUAL, so the
 * scanout's retrace timer never reaches a frame here. x-test-fire-retrace
 * fires exactly the hook that timer drives; the per-frame timer wiring itself
 * is the foundation's and is covered by a running guest (the swap-probe boot).
 */


/*
 * The retrace interrupt carries the retrace byte's vector, not the softsync
 * byte's, and fires at every retrace once routing is programmed whether or
 * not a swap is armed -- the driver's vblank counters and interval-deferred
 * swaps advance only in that ISR. Before routing, a retrace sends nothing.
 */

/*
 * The arm is a toggle mask latched at the retrace: the captured swap's
 * window-24 bit flips bit 24 of the displayed-buffer status, a second swap
 * flips it back, and a two-window mask flips both bits. A retrace with
 * nothing armed flips nothing. The buffer-select doublewords the driver
 * pushes ahead of the arm (0x608/0x609) neither flip a buffer nor raise an
 * interrupt.
 */

/*
 * Arm writes between two retraces accumulate: separate windows issued before
 * one retrace all flip there, and the ISR's re-arm of a window still pending
 * does not cancel the other windows' flips.
 */

/*
 * The set and clear registers: for the window ids whose swap is due, the
 * kernel writes those that must show buffer 1 to ODSY_SWAP_CONTROL and the
 * rest to the companion, as its reset writes every id to the companion. The
 * selects latch at the next retrace and not before (INFERRED), when
 * ODSY_DISPLAYED_BUFFER reads them back; the last write for an id before
 * the retrace wins.
 */

/*
 * A command-FIFO word this grammar does not recognize is reported once,
 * by word rather than by address (odyssey_cmd_unimplemented(),
 * hw/misc/sgi-odyssey.c), and leaves the framebuffer untouched -- unlike
 * every established register-select, tagged opcode or literal template,
 * which either draws or is a documented no-op.
 */

/*
 * odyssey_unimplemented() and odyssey_cmd_unimplemented() used to share one
 * SGI_ODYSSEY_UNIMP_REPORTS-entry table: on a real boot the command FIFO's
 * own run of unmodeled words filled it before the driver ever touched an
 * unmodeled register, so that register access never produced a single -d
 * unimp line. Filling the FIFO-word budget here (redeclared as
 * ODSY_UNIMP_REPORT_BUDGET, include/hw/misc/sgi-odyssey.h's
 * SGI_ODYSSEY_UNIMP_REPORTS) and then touching one unmodeled register
 * proves the register budget is a separate table, untouched by it.
 */
#define ODSY_UNIMP_REPORT_BUDGET 64


/*
 * The kernel driver's context switch: a single 8-byte store
 * to ODSY_CTX_SWITCH_PORT completes instantly by writing a nonzero word
 * into the shadow page ODSY_CTX_SHADOW_ADDR_UPPER/_LOWER name, at the
 * offset the driver polls (ODSY_CTX_SWITCH_DONE_OFFSET) -- no interrupt,
 * no command-FIFO involvement.
 */

/*
 * Command work after the store (hw/misc/sgi-odyssey.c). Once a processor's
 * command-FIFO store has run longer than a slice, the stores that follow
 * wait in a queue and run in slices on the board's thread, so the
 * processor can take its scheduler ticks while the board draws. qtest has
 * no processor; x-test-slice-words queues every command store and runs
 * that many a slice. The machine is let run (qtest executes no guest
 * code) so the slices' timer fires as the test steps the clock.
 */
/* The model's command-FIFO low-water mark, in waiting stores. */
#define WORK_CFIFO_LOW_WATER 16


/* The stores still waiting: the command FIFO's level. */

/*
 * One slice: step the clock past the slice's timer and wait for the
 * board's thread to run it, one store here.
 */


/* Two host-write fences, slot 2 then slot 3, each three words. */

/*
 * The stores return with their work waiting; it runs one store a slice
 * as the clock steps, in order, and its fences land when it does.
 */

/*
 * A context switch waits behind the commands before it: the kernel polls
 * the done word, which the board writes only once those have run.
 */

/*
 * A read of a register the work may change finishes the work first; the
 * software token, which no command touches, is answered at once.
 */

/*
 * The flow-control target store (+0x1074) is a direct register write: the
 * kernel stores it, issues a sync and clears +0x107c with no wait on the FIFO.
 * The store does not finish the queued command work. Only the store is pinned:
 * a read of the register waits like any other.
 */

/*
 * While stores wait the FIFO is neither empty nor below low water, in
 * the status the kernel's credit flow control reads before it sleeps on
 * the low-water interrupt; it reads ready again once they have run.
 */

/*
 * The kernel's credit flow control: it clears low water, finds the FIFO
 * above its low-water mark, enables the source and sleeps until the
 * interrupt. Low water is not raised while 16 or more stores wait, and is
 * raised, with its interrupt, as the level falls below that mark, while
 * stores still wait.
 */

/*
 * A counted store's credit comes back when the board takes it into its
 * command FIFO, not when its work runs: the oldest 64 waiting stores (the
 * model's FIFO depth) have their credits back, and each store behind them
 * gets its credit as the work ahead runs and it moves up. The node-widget
 * map sends the board's credits to PI0 slot A. A qtest store is not
 * charged on the way in, so the count rises by the credits returned.
 */
#define WORK_CFIFO_DEPTH 64
#define WORK_PI_CREDIT_A (BEDROCK_NODE0 + 0x308)
#define WORK_GFX_MAP_0 (BEDROCK_NODE0 + 0x400140)


/*
 * The kernels' FIFO set-up stores 0x6b1, 0x6b3 and 0x6b2; their roles are
 * unknown. Run all the work, so that the set-up stores have reached the
 * board.
 */
#define ODSY_STATUS0_FIFO_HIGH_WATER 0x00008000
#define ODSY_INTR_FIFO_HIGH_WATER 0x02000000



/*
 * MODEL CONTRACT ONLY, no evidence for the hardware: the roles of 0x6b2 and
 * 0x6b3 are unknown. The model compares the FIFO's level in words against
 * the written 0x6b2 for status bit 15 and flag bit 25, a doubleword store
 * counting two. Bit 17 and flag bit 9 keep the model's 16-word low-water
 * threshold, matched to its 64-store credits, whatever 0x6b3 says: a
 * threshold the level never reaches would stop the kernel sleeping the
 * writer.
 */

/*
 * MODEL CONTRACT ONLY, no evidence for the hardware: the model applies
 * 0x6b2 to status bit 15 and only stores 0x6b3. With 0x6b2 = 12 and
 * 0x6b3 = 8, eight words leave bit 15 clear; swapped, they set it. Flag
 * bit 25 is covered by command-fifo-water-marks.
 */

/*
 * MODEL CONTRACT ONLY: the FIFO's depth is unknown and the model's depth
 * is its own choice. Stored 0x6b1 and 0x6b2 values (256 and 32192, as the
 * kernels write them) do not widen the credits: only the oldest 64 waiting
 * stores, the model's depth, have their credits back, so the PI still
 * holds back a writer that runs ahead of the model's slow board.
 */

/*
 * A credit the board owes for a store still waiting outside its FIFO
 * settles when software rewrites the node-widget map entry naming the
 * board: it is delivered under the entry as it stood, and the board's later
 * repayment is dropped. IRIX's detach zeroes the entry and then reads the
 * counter into the flow's saved count, so without this the count would be
 * short by every owed credit (the node's model choice).
 */

/* A stopping machine finishes the work; reset abandons it. */

/*
 * With no shadow address programmed -- the reset value, and the shape a
 * board that never received the driver's 0x4004/0x400c writes would still
 * have -- the switch has nowhere to complete into. hw/misc/sgi-odyssey.c
 * logs a guest error and writes nothing, rather than guessing an address.
 */

/* An index-mode fill of a rectangle with one PseudoColor index. */

/*
 * The colormap word stream. The X server loads the PseudoColor palette
 * through ODSY_BACKEND_SELECT as counted records: a header word names an
 * entry index and a count, then that many data words land in consecutive
 * lookup-RAM entries. This drives the note's own suggested contract test -- a
 * three-entry record at base 0x1100 split across two 8-byte stores and closed
 * by a 4-byte count-0 pad -- and proves the whole indexed-fill path: a fill
 * through drawable 1 (whose display-mode selects group 17 at base 0x1100)
 * resolves each index to the colour just loaded. It also pins the critical
 * constraint that a following count-1 I2C selector still reaches the I2C
 * command register, unchanged by the rework.
 */

/*
 * The four corner vertices of a QUADS rectangle and the flush tail every fill
 * ends with, shared by the id-plane-write helper below.
 */

/*
 * The X server's drawable-id plane write over a rectangle: the 0x1023
 * plane-mask block, the 0x1017 destination-select block with the id-plane
 * constant as its third operand, a COLOR_INDEX word carrying id << 3, then
 * the QUADS rectangle.
 */

/*
 * A colour-index fill preceded by the colour destination-select a real fill
 * always re-sends, so the id-plane path stays selected only for the fill that
 * asked for it.
 */

/*
 * The drawable-id plane and per-pixel colour resolution. The X server's
 * drawable-id plane write carries the id-plane destination constant: the
 * model must write the did plane under the rectangle and leave the colour
 * framebuffer alone, then a later colour-index fill over the region must
 * resolve through the drawable the plane write assigned, not a fixed
 * drawable. This is exactly the account-panel bug: the model used to paint
 * the id-plane write as a colormap fill, producing the black band.
 */

/* A 32-word pattern bitmap load: 0x3c4e carries words 0-15, 0x3c4f 16-31. */

/*
 * The one-bit pattern-quad text path. The greeter draws every text label this
 * way: load a 32x32-bit bitmap through the 0x3c4e/0x3c4f register bursts,
 * select the 32x32 shape with 0x043f, enable pattern mode with 0x0404 (bits 3
 * and 4), set a colour, then draw the string's bounding box as a QUADS fill.
 * A set pattern bit paints the colour; a clear bit leaves whatever the
 * background held. This pins that: a green pattern (index 1) drawn over a red
 * background (index 0) shows green where a bit is set and red where it is
 * clear, with bit 31 the leftmost pixel, row 0 the top row, and word v the
 * row-v bits of the 32x32 shape.
 */

/* Clipping a quad must keep the pattern anchored to its signed first corner. */

/*
 * Shape bit 4 makes the pattern opaque: clear bits take the background the X
 * server put in 0x0c21's constant colour, an index in operand 1 bits 23:12
 * or 12-bit red, green and blue. This is bitmap(1)'s arrow buttons, a
 * FillOpaqueStippled rectangle: shape 0x14, mode 0xa0018, 0x0c21 = 0x200,
 * background << 12, 1.
 */
#define ODSY_CMD_BLEND 0x00010c21
#define ODSY_PATTERN_SHAPE_OPAQUE 0x10


/*
 * Solid axial independent lines in the captured default-cap mode include
 * both endpoints. Strips retain half-open coverage, and stippled lines use
 * bit k for the k-th covered pixel from the first vertex, k = 1 next to it.
 */
#define ODSY_CMD_LINE_STIPPLE 0x00010c48
#define ODSY_GL_LINES 0x00000001
#define ODSY_GL_LINE_STRIP 0x00000003
#define ODSY_GL_POLYGON 0x00000009
#define ODSY_RED 0xff0000ff
#define ODSY_GREEN 0x00ff00ff
#define ODSY_BLUE 0x0000ffff




/*
 * An opaque stippled span, as the X server fills a FillOpaqueStippled
 * polygon (4Dwm's icon faces): 0x043f bit 4 with the line stipple on, so
 * the clear bits take the 0x0c21 constant colour's index, here 2 (blue),
 * and the set ones the current index 1 (green).
 */

/*
 * The X server's stippled-span routine never writes 0x043f: it marks a
 * FillOpaqueStippled span by 0x0404 bit 17 and a 0x0c21 of ONE, ZERO with
 * the background as constant colour, and leaves bit 17 clear for
 * FillStippled. 4Dwm's Welcome_to_SGI
 * floor arrives under shape 0x5, left by an earlier pattern fill: index 8
 * over background 0xb. A stale shape without the opaque bit and bit 17 set
 * must paint the clear bits in the background (index 2, blue); a stale
 * opaque shape with bit 17 clear must leave them alone, and so must bit 17
 * with any blend factors but ONE, ZERO.
 */

/* Extreme endpoints must finish and keep stipple phase at the first vertex. */

/*
 * Integer primitives stream: the command FIFO has no batch size, so a LINES
 * block, a strip and a polygon of more than 128 vertices draw every piece,
 * and integer POINTS paint the pixel each vertex names. Nothing is reported
 * truncated or unmodeled.
 */
#define ODSY_GL_POINTS 0x00000000


/*
 * The X server's GC function on integer primitives: 0x0422 carries it and
 * 0x0404 bit 19 (index) or bit 20 (RGB) enables it. xdm's text-field caret
 * is a one-pixel QUADS rectangle drawn with GXxor in index text ^ background
 * (0x07 ^ 0x11 = 0x16), so drawing it twice must restore the field.
 * bitmap(1)'s grid lines and squares are GXxor too.
 */
#define ODSY_CMD_LOGIC_OP 0x00010422
#define ODSY_MODE_INDEX_LOGIC_OP (1u << 19)
#define ODSY_MODE_RGB_LOGIC_OP (1u << 20)


/* A raster-box coordinate reaches the board as a float bit pattern. */

/*
 * Open a BEGIN-0xa image over the box (x1, y1)-(x2, y2) (top-left inclusive,
 * bottom-right exclusive): the trigger state word, BEGIN 0xa, the ten box
 * floats with the corners at 4, 5, 7 and 8, and the (0, 0) vertex.
 */

/*
 * The X server's 24-bit TrueColor pixel for colour 0xRRGGBB: red mask 0xff,
 * blue mask 0xff0000, so the word 0x00BBGGRR, which source code 0x4c carries
 * as the bytes A, B, G, R.
 */
#define ODSY_X_PIXEL(rgb) \
    ((((rgb) & 0xffu) << 16) | ((rgb) & 0xff00u) | (((rgb) >> 16) & 0xffu))

/*
 * BEGIN-0xa image raster, format 0x11: the account icons. A small box filled
 * with distinct X pixels pins the raster order -- left to right,
 * wrapping at the box's exclusive right edge one row down -- and that each
 * word paints directly as colour with an opaque alpha, leaving the pixels just
 * past the box untouched.
 */

/*
 * A burst whose header names a source format the model has no layout for
 * paints nothing and is reported once, rather than guessing a layout from
 * the burst tag. The code here is RED bytes (format 4, type 2), which no
 * burst case decodes; the box stays as it was and the next header with a
 * known code paints again.
 */

/* Decreasing box endpoints walk the same payload in the opposite directions. */

/* Mixed endpoint directions still advance X first, then Y. */

/* An equal endpoint empties its axis without consuming the next image. */

/* A decreasing interval may start outside the screen and clip per pixel. */

/* Screen image PIO adds the signed window origin before screen checks. */

/*
 * The header's format code, not the burst tag, lays out the bytes: 0x4b one
 * 0xRRGGBBAA word a pixel, 0x49 three packed bytes (a pixel may span two
 * words), 0x42 one luminance byte. All three under the same 0x11 tag the X
 * server's 0x00RRGGBB icons use.
 */

/*
 * Luminance sources into an RGBA window take their burst tag from the expand
 * flag: 0x62 and 0x68 under 0x12 (16-bit components, the earlier one in the
 * high half), 0x48 under 0x11 (packed bytes, luminance then alpha). The same
 * codes under 0x10 are the luminance-object control. Pairings the table does
 * not list are refused, logged, and paint nothing.
 */

/*
 * Source codes that carry an alpha component keep it. A GL image into the
 * colour buffer lands with the alpha the source gave: 0x4b one 0xRRGGBBAA
 * word a pixel, 0x48 luminance then alpha, both on the 0x11 tag.
 */

/* The same rule by DMA to the colour buffer (source format 0x4b). */

/*
 * Source code 0x4c (bytes A, B, G, R) into a GL texture object keeps A,
 * both by pixel burst and by DMA. Written to the screen it still lays an
 * opaque alpha: the X server's 24-bit images share the code with an A of
 * zero, and what the board does with that byte in a window is not settled.
 */

/* SHORT groups count 32-bit words and carry two RGBA16 words per pixel. */

/* A partial SHORT pixel cannot cross its group or start another format. */

/*
 * BEGIN-0xa image raster, format 0x10: four colour indices per word. This pins
 * the colormap lookup, index 0 painted like any other index (black in the X
 * server's colormap: a bitmap's foreground in xbiff and Inventor's viewer
 * buttons), and a bounded group's padding being dropped so it never wraps
 * into the next row.
 */

/*
 * Source format 0x61, as IRIS GL writepixels sends it (mandel): a 16-bit
 * colour index a pixel, two to a word, high half first. A 3x1 image over an
 * index-1 background takes the indices 0x168, 0x002 and 0xfff, and the
 * fourth half, past the header's count of 3, is dropped. Read a byte at a
 * time, the word 0x01680002 would paint indices 1, 0x68 and 0.
 */

/*
 * A colour-index image wider than one burst, as the X server sends its root
 * background: a 56x3 box whose first group is a header with count 0 and
 * three full 16-pixel bursts, and whose later groups each start with a
 * header of count 8 (bit 16 set), an 8-pixel burst that finishes the
 * previous row, then three full bursts. Every pixel of the first two rows
 * and the first 48 of the third is painted; the last 8 of the third stay
 * the background.
 */

/*
 * The true-colour OpenGL path: a flat single triangle drawn through the shared
 * GL context and software rasterizer (hw/display/sgi/gl-context.h,
 * rasterizer.h), routed off the greeter's integer 2D path by its float words.
 * The word stream is the probe's identity triangle: glColor3f(1, 1, 0)
 * yellow, glBegin(GL_TRIANGLES), three glVertex2f in normalized device
 * coordinates, glEnd. Where it lands comes from the client's window
 * transform (matrix slot 0x00, the viewport) and the kernel's window
 * origin.
 */
#define ODSY_GL_COLOR_3F 0xc580cc0e
#define ODSY_GL_VERTEX_2F 0x8080c801
#define ODSY_GL_TRIANGLES 0x00000004
#define ODSY_GL_QUADS 0x00000007
#define ODSY_GL_QUAD_STRIP 0x00000008
#define ODSY_GL_TEX_RECT 0x8f80b968
#define ODSY_GL_MATRIX_SELECT_WINDOW 0x34008000
#define ODSY_GL_MATRIX_SELECT_TEXTURE 0x34008014
#define ODSY_GL_MATRIX_LOAD 0x9080bdc8
#define ODSY_GL_RECT 0x8f80a944


/*
 * The window transform the probe loads through slot 0x00 for its 128x128
 * window, row-major on the wire: x' = 64x + 64, y' = -64y + 63.996, z
 * scaled by 2^32. Window row 0 is the top.
 */

/*
 * The same shape for a 200x150 window, as the library builds it:
 * 100, 0, 0, 100 / 0, -75, 0, 74.99609375 / 0, 0, 2^32, 2^32 / 0, 0, 0, 1.
 */


/*
 * The four floats the library loads behind matrix index 16 after every
 * combined matrix, (-0, -0, -0, fourth); the fourth's sign orients depth.
 */
#define ODSY_GL_MATRIX_SELECT_16 0x34008010
#define ODSY_GL_LOAD_4F 0x908091df


/*
 * A 128x128 window at the screen origin under the reset clip: the triangle
 * lands in window pixels -- vertices (16, 112), (112, 104) and the apex
 * (56, 17), row 0 at the top -- so its apex is up, as the probe's GL
 * coordinates intend. The model's old whole-frame mapping drew it upside
 * down, apex at the bottom.
 */

/*
 * An unmodeled word still names its operand count in bits 13:10, and the
 * parser passes over that many words: here 0x3cf8, a 16-operand word the
 * kernel's context restore sends, whose 16 operands happen to spell a
 * whole yellow triangle. Read as commands, they drew it; passed over, they
 * draw nothing, and the same triangle sent next draws. A GL-class word with
 * bit 23 clear, the restore's 0x9000bda2, takes none: the triangle right
 * after it draws.
 */

/*
 * A triangle queued behind the store that carries it is drawn on the
 * board's thread as the clock steps, without the big lock, to the pixels
 * the synchronous board drew (test_command_fifo_gl_integer_triangle).
 */

/*
 * Blending is for RGBA fragments only (OpenGL 1.2.1, 4.1.6): a colour-index
 * drawable with 0x0404 bit 17 set and glBlendFunc(GL_SRC_ALPHA,
 * GL_ONE_MINUS_SRC_ALPHA) (0x0c21 0x639) draws its index unchanged and
 * reports no missing read-back planes.
 */

/*
 * The X server's FillOpaqueStippled polygon in a colour-index drawable, as
 * 4Dwm fills its icons' checkered faces (words from a traced xrefresh):
 * 0x0404 0xa0018 sets the pattern bits, blend and index logic op, 0x0c21
 * names background index 0xb with factors ONE, ZERO, 0x043f 0x10 selects
 * the GL stipple, opaque, and a 50% checker is loaded before the integer
 * triangle in index 4. Set stipple bits take index 4 and clear ones 0xb.
 */






/* Original translation fixture: (2, 3) becomes (42, 63). */



/*
 * Both X11 formats ignore a combined matrix left by a preceding GL draw.
 * The captured CapNotLast line mode also exercises synthetic points and fills.
 */



/* Default and round caps emitted identical packets in the TrueColor capture. */






/*
 * Vertical direction is a synthetic mechanism check, not a native cap capture.
 */

/* Synthetic off-screen int32 endpoints must visit only framebuffer pixels. */



/*
 * glClear of the colour buffer. The GL library clears a window by sending,
 * inside BEGIN 7, a screen-aligned rectangle: 0x8f80a944, the clear colour
 * R, G, B, A and two corners (x, y, z) in window pixels. These are the
 * probe's words from its glClearColor(0, 0, 1, 1) clear of its 128x128
 * window.
 */


/*
 * A clear of a whole window in colour (r, g, b), corners (0, 0) and (w, h)
 * as the GL library's glClear implementation sends them; each argument is
 * IEEE-754 float bits.
 */

#define ODSY_F_ZERO 0x00000000
#define ODSY_F_ONE 0x3f800000
#define ODSY_F_150 0x43160000
#define ODSY_F_200 0x43480000
#define ODSY_PLANE_BLUE 0x0000ffffu
#define ODSY_PLANE_RED 0xff0000ffu
#define ODSY_PLANE_YELLOW 0xffff00ffu

/*
 * The drawable-register block as perfly's context switch sends it, eight
 * 8-byte stores of a word and its one operand: 0x608 to 0x60f. Each of
 * 0x60a and 0x60c to 0x60f takes its operand, so none of the operands is
 * parsed as a command, and a clear sent after them still draws. The first
 * of those words is reported once, with its operand.
 */

/*
 * The kernel driver's buffer clear: inside BEGIN 0xa, one 0x8f80a92f record
 * per strip of the window -- colour R, G, B, A and two corners (x, y, z) --
 * as ivview's clears arrive. Two strips side by side fill [0, 128) x
 * [0, 128) blue and nothing beyond it, and no word of either record is
 * parsed as a command.
 */

/*
 * With the origin at (0, 0) the rectangle's window pixels are plane pixels:
 * exactly [0, 128) x [0, 128) turns blue (plane word 0x0000ffff), the upper
 * edges exclusive, and nothing else changes.
 */

/*
 * The probe's own order: window transform, clear, triangle. The clear covers
 * the window and the triangle lands on the blue ground, apex up.
 */

/*
 * The combined matrix the swap probe loads through slot 0x00 under
 * glOrtho(-2, 2, -2, 2, -1, 1) for the same 128x128 window, as the
 * probe's: 32, 0, 0, 64 / 0, -32, 0, 63.996 / -0, -0, 2^32, -2^32 / 0, 0,
 * 0, 1. The ortho's 0.5 scale is folded in with the window map.
 */

/* A yellow glVertex2f triangle; v holds three x, y pairs as float bits. */

/*
 * A guest reset mid-primitive leaves the shared GL context's open polygon
 * vertex buffer still allocated: push_triangle() above always closes with
 * ODSY_CMD_GL_END first, but BEGIN alone (no END) leaves it open.
 * sgi_gl_init() discards that pointer by overwriting the whole context with
 * a zeroed one rather than freeing it first, so no guest-observable register
 * shows the leak; an address-sanitizer build's LeakSanitizer is what catches
 * it, at process exit. This test's own job is pinning that the reset still
 * completes and leaves the device responsive with the primitive left open.
 */
static void test_reset_mid_primitive_does_not_hang(void)
{
    QTestState *qts = board_start("");

    user_cmd_push(qts, ODSY_CMD_GL_BEGIN);
    user_cmd_push(qts, ODSY_GL_TRIANGLES);
    user_cmd_push(qts, ODSY_GL_VERTEX_2F);
    user_cmd_push(qts, 0x42200000);
    user_cmd_push(qts, 0x42200000);
    /* No ODSY_CMD_GL_END: reset lands with the polygon still open. */

    qtest_system_reset(qts);

    g_assert_cmphex(reg_read(qts, ODSY_CONTROL), ==, SLOT);

    board_quit(qts);
}

/*
 * A copy's size operands are 16 bits each, so a guest can ask for 65535 by
 * 65535 pixels. The engine once sized its staging buffers from them and
 * asked the host for 17 GB, which aborted the process. The copy is bounded
 * to the planes' span now, and the board answers after it.
 */
static void test_command_fifo_copyrect_large_offscreen(void)
{
    QTestState *qts = board_start("");

    cmd_push(qts, ODSY_CMD_COPY_RECT_PREFIX);
    cmd_push(qts, ODSY_CMD_COPY_RECT_PREFIX_ARG);
    cmd_push(qts, ODSY_CMD_COPY_RECT_TRIGGER);
    cmd_push(qts, 0x00002000);
    cmd_push(qts, 0);                 /* SRC */
    cmd_push(qts, 0x80502050);
    cmd_push(qts, 0xffffffff);        /* SIZE: 65535 by 65535 */
    cmd_push(qts, 0x82223042);
    cmd_push(qts, 0x00002000);
    cmd_push(qts, 0xffffffff);        /* DST */
    cmd_push(qts, 0x3222204b);
    cmd_push(qts, ODSY_CMD_QUICK_FLUSH_1);
    cmd_push(qts, ODSY_CMD_QUICK_FLUSH_ARG);
    cmd_push(qts, ODSY_CMD_STROBE);
    cmd_push(qts, ODSY_CMD_STROBE);

    g_assert_cmphex(reg_read(qts, ODSY_IDENTITY), ==, IDENTITY_DEFAULT);

    board_quit(qts);
}

/*
 * The projection arrives folded into slot 0x00. Under that ortho matrix
 * the probe's triangle lands at half size about the window centre --
 * (40, 88), (88, 84) and the apex (60, 40.5) -- so pixels the identity
 * triangle covers near its corners stay clear. A second triangle whose
 * object coordinates run past 1, (1, -1) .. (1.75, 0), still lies inside
 * the window, at (96, 96) .. (120, 64), and is drawn: the view volume is the
 * ortho's -2..2, not the model's earlier reading of the matrix as a smaller
 * viewport, which clipped at x 96.
 */

/*
 * Slot 0x14 is the texture matrix (the GL library's texture-matrix
 * validation), not the projection. A half-scale load there leaves the
 * identity triangle exactly where the combined matrix alone puts it.
 */

/*
 * A 200x150 window at (300, 200), placed the way the kernel places the
 * probe's: origin (300, 200), one rectangle (300, 200) .. (499, 349).
 * Distinct x and y catch swapped origin operands, which the
 * probe's (256, 256) cannot.
 */

/*
 * A clear of the 200x150 window is large enough to draw in bands of rows,
 * and the GL target lets it: the clear starts the rasterizer's band
 * workers, colours every pixel of the window, including the rows on each
 * side of every band boundary, and leaves the one-pixel frame around it.
 */

/*
 * With x-raster-bands off the same clear draws on the calling thread
 * alone: no band worker is started, and the window still fills.
 */

/*
 * The client's window-relative clear and triangle land inside the kernel's
 * window: the clear covers exactly (300, 200) .. (499, 349), and the triangle
 * -- vertices (325, 331.25), (475, 321.875) and the apex (387.5, 219.92) --
 * sits inside it apex up. Nothing outside the window changes, including the
 * old whole-frame centroid (613, 402).
 */

/*
 * Two kept rectangles, the window's left and right quarters: a whole-window
 * clear paints inside both and not the gap between. Then all four empty: a
 * red clear paints nothing at all.
 */






/*
 * A non-zero 0x840 pair whose second operand has bit 16 clear is a decoded,
 * disabled id test: nothing is reported and every later write lands.
 */






/*
 * The GL feature probes' window: 128x128 at (256, 256), one clip
 * rectangle, the probe's identity combined matrix and the four floats
 * the library loads behind matrix index 16 with it, (-0, -0, -0, 1).
 */
#define ODSY_REG_GL_MODE 0x00010404
#define ODSY_GL_MODE_SMOOTH 0x02002200
#define ODSY_GL_MODE_FLAT 0x02003200
#define ODSY_MODE_GL_LINE_STIPPLE (1u << 3)



/*
 * smooth.c's two triangles, as the probe's: each glColor3f travels before its
 * vertex, and only 0x0404 bit 12 tells the flat one from the smooth one.
 * Under GL_FLAT the whole right triangle takes its last vertex's white;
 * under GL_SMOOTH the left one blends red, green and blue. The smooth values
 * are the shared rasterizer's, which the offline replay of the capture
 * matches where sampled.
 */

/*
 * The left edge sits 0.75/256 pixel past the centre of column 40, so only
 * a floor snap covers it; (0.3, 0.1, 0.9) stores as 0x4c19e6 under
 * floor(256 c), where round(255 c) gives 0x4d1ae5.
 */

/*
 * Depth: 0x0404 bit 16 the depth test, 0x0420 bits 2:0 the comparison, 0x0452
 * bit 24 the depth write and bits 23:20 the colour write mask; glVertex3f is
 * 0x8080cc03, and glClear of the depth buffer is the colour clear's rectangle
 * with the depth write bit set and the clear depth, d x 2S, as its z.
 */
#define ODSY_GL_VERTEX_3F 0x8080cc03
#define ODSY_REG_DEPTH_FUNC 0x00010420
#define ODSY_REG_WRITE_MASK 0x00010452
#define ODSY_GL_MODE_DEPTH_FLAT 0x02013200
#define ODSY_WRITE_ALL 0x01fff000        /* the clear: depth and colour */
#define ODSY_WRITE_DRAW 0x01f00000       /* a draw: depth and colour */
#define ODSY_WRITE_DEPTH_ONLY 0x010ff000 /* a depth-only clear */
#define ODSY_GL_FUNC_LESS 1
#define ODSY_GL_FUNC_GREATER 4
#define ODSY_DEPTH_2S 0x4fffffc0         /* 2S: depth 1.0 */
#define ODSY_PLANE_CYAN 0x00ffffffu

/* The rectangle clear of the 128x128 window, colour (r, g, b), depth z. */

/* One flat glVertex3f triangle in colour (r, g, b); v holds 3 x, y, z. */

#define ODSY_GL_COLOR_4F 0xc580d015 /* 4 floats: R, G, B, A */

/* One flat glVertex3f triangle in colour (r, g, b, a); v holds 3 x, y, z. */

/* Synthetic perspective coordinates test the shared clipping approximation. */




#define ODSY_REG_FOG 0x0001181a
#define ODSY_MODE_FOG (1u << 22)


/* The local curve policy uses the fragment's window depth, 0.25 here. */

/* Native packets exercise the local curve policy, not a board measurement. */


/*
 * The probe's phases of depth.c. Under GL_LESS after a clear to 1.0 the
 * near yellow triangle stays in front where the far cyan one overlaps it;
 * cyan still covers what only it reaches. Under GL_GREATER after a clear to
 * 0.0 cyan wins the overlap. With the test off the last drawn, cyan, wins.
 */

/*
 * x-gpu: the same random flat scenes on the GPU and the scalar path leave the
 * same plane words; stores queue so draws run in head-thread slices.
 */




/*
 * Alpha test: 0x0404 bit 14 is GL_ALPHA_TEST, and 0x041e carries the function
 * in bits 14:12 (GL_NEVER = 0 through GL_ALWAYS = 7) and the reference in
 * bits 11:0 under the depth comparison's own 12-bit rule (value / 4096.0).
 */
#define ODSY_MODE_ALPHA_TEST (1u << 14)
#define ODSY_REG_ALPHA_FUNC 0x0001041e
/*
 * A stored fragment keeps its own alpha: round(0.25 * 255)
 * (odyssey_float_channel).
 */
#define ODSY_PLANE_YELLOW_QUARTER_ALPHA 0xffff0040u


/*
 * Blend and logic op: 0x0404 bit 17 is a computed GL_BLEND enable, bits 19
 * and 20 are GL_INDEX_LOGIC_OP and GL_COLOR_LOGIC_OP, 0x0c21 carries the
 * blend factors, equation and constant colour, kept whatever bit 17 says,
 * and 0x0422 the logic op mode.
 */
#define ODSY_MODE_BLEND (1u << 17)
#define ODSY_MODE_COLOR_LOGIC_OP (1u << 20)
#define ODSY_REG_BLEND 0x00010c21    /* 3 operands */
#define ODSY_REG_LOGIC_OP 0x00010422
#define ODSY_PLANE_GREEN 0x00ff00ffu
/*
 * push_depth_clear's rect always writes alpha 1, so a draw's own alpha 1
 * minus that background alpha is 0, not 1: white RGB survives, alpha
 * does not.
 */
#define ODSY_PLANE_WHITE_ZERO_ALPHA 0xffffff00u
#define ODSY_PLANE_ZERO 0x00000000u



/*
 * The sign behind index 16 orients depth. glOrtho(-1, 1, -1, 1, -1, 1)
 * negates the depth row (S z - S) and sends -1: z = +0.5 is then nearer,
 * so under GL_LESS cyan wins the overlap. glFrustum(-1, 1, -1, 1, 1, 3)
 * sends 3S z + 3S over w = -z with -3: the yellow triangle at eye z -1.5
 * is nearer than the cyan one at -2.5 and wins.
 */

/*
 * amesh's literal combined matrix and block 16, from a guest trace: it calls
 * gluPerspective with the model-view selected, so block 16 is the
 * model-view's w row times d, (-0, -6.84, -2.31, 65.93), the same as the
 * combined matrix's fourth row. The depth is row 2 over the whole row, 1 -
 * 2e-9 on the floor of its mesh and just past 1 by single-precision
 * rounding at y = 2. A wall at z = -25 from the floor to y = 2 then draws
 * from its base (50, 38) to near its apex (50, 6). Dividing by block 16's
 * fourth float alone put it at depth 1.67 to 1.88 and clipped all of it.
 */

/* Native orthographic rows put the depth scale in block 16's fourth word. */

/* Zero and non-finite block words keep the previous sign-only mapping. */

/*
 * glFrustum(-1, 1, -1, 1, 1, 3)'s captured rows: the depth row 3S z + 3S
 * over the block-16 word -3 is the eye-linear depth -(z + 1) / 2, 0.5 at
 * eye z -2. OpenGL's depth there is 0.75, and the depth row over w and -3
 * would be 0.25, so clears at 0.4 and 0.6 tell all three apart.
 */

/*
 * pfCity's rows put its scene a few board units past depth 0: a depth row
 * of 0.2 z - 8.5 over the block-16 word -0.2 gives (-z + 42.5) / 2S, about
 * 1.7e-8 at eye z -100 and -101. A 24-bit fixed-point store holds both as
 * 0, and a float projection row cannot carry either as a difference from
 * w, so the nearer triangle, drawn second, would fail GL_LESS; the board's
 * floating-point depth keeps them apart.
 */

/*
 * glClear(GL_DEPTH_BUFFER_BIT) alone: the colour write mask is 0, so the
 * colour operands are ignored; the test passes arbitrary non-zero ones to
 * prove it. No colour changes; the depth becomes 0.25, so a GL_LESS draw
 * at depth 0.75 (z +0.5) is hidden and one at 0.05 (z -0.9) paints.
 */

/*
 * Lighting (section 1).
 * light.c's words: the front material, the light-model ambient and light 0's
 * colours (class 0x32) and geometry (class 0x31, a directional light down
 * +z), loaded under the 0x19a stream entry as the library does, then its
 * triangle with a normal before each vertex. Lighting is on only when the
 * geometry program the library sets is a lit one; the model recognises it by
 * its routine addresses.
 */
#define ODSY_GL_NORMAL_3F 0xc180cc19
#define ODSY_PROG(cls, v) \
    (((uint32_t)(cls) << 24) | 0x8000u | ((v) & 0x3ffu) | \
     ((((v) >> 10) & 1u) << 23))


/* The probes' lit triangle, smooth, under the current colour red. */

/* Constant memory: select index i, store a, as the GL library writes it. */

/* The per-vertex program: 0x33, then the three entries, 0x2c last. */


/* Quit, then return the unimplemented-feature log and remove it. */


/*
 * Stencil: 0x0404 bit 15 is GL_STENCIL_TEST, and 0x041f carries the function
 * in bits 27:25 (GL_NEVER = 0 through GL_ALWAYS = 7), the reference in bits
 * 7:0, the value mask in bits 15:8, and three 3-bit ops -- fail 24:22,
 * depth-fail 21:19, depth-pass 18:16 -- KEEP 0, ZERO 1, REPLACE 2, INCR 3,
 * DECR 4, INVERT 5.
 *
 * A register-level test confirms that a clean library-shaped word (ALWAYS,
 * REPLACE/REPLACE/REPLACE) decodes with no complaint, and that the two op
 * codes the board never defines, 6 and 7, are reported rather than silently
 * treated as one of the five real ones.
 */
#define ODSY_MODE_STENCIL_TEST (1u << 15)
#define ODSY_REG_STENCIL_FUNC 0x0001041f



/*
 * The stencil planes: glClear's rectangle under GL_ALWAYS and GL_REPLACE
 * with reference 0 clears them, the yellow triangle writes 1 under
 * GL_ALWAYS and GL_REPLACE, and a cyan triangle over the whole window under
 * GL_EQUAL 1 and GL_KEEP then paints only where the yellow one did.
 */

/*
 * Cull face (proposal test 6): 0x404 bit 8 is GL_CULL_FACE, bits 10:9 the
 * face it culls, 01 GL_BACK, 10 GL_FRONT. With GL_BACK on, the back-facing
 * (CW) triangle is dropped and the front-facing (CCW) one survives; with
 * GL_FRONT the surviving face swaps. The front/back determination this
 * exercises is the same one the polygon-mode test below depends on: a wrong
 * front-face sense here would swap which triangle each mode drops.
 */
#define ODSY_MODE_CULL_FACE (1u << 8)
#define ODSY_MODE_CULL_BACK (1u << 9)
#define ODSY_MODE_CULL_FRONT (2u << 9)

/*
 * odsy_near_yellow with its last two vertices swapped: same triangle, the
 * opposite winding. Also reused by the polygon-mode test below.
 */


/*
 * Polygon mode: 0x0415 packs front-face mode in bits 3:2 and back-face mode
 * in bits 1:0, POINT = 0, LINE = 1, FILL = 2. Front LINE, back FILL on a CCW
 * (front- facing) triangle draws no interior; the same triangle wound the
 * other way is now the back face and fills.
 */
#define ODSY_REG_POLYGON_MODE 0x00010415


/*
 * Line width and point size: 0x084a packs the line width in operand 0 and the
 * point size in operand 1, each trunc(size * 128) in bits 23:0. Counting how
 * many pixels a horizontal line or a single point lights up, rather than
 * asserting exact positions, is sensitive to whether the register reached the
 * shared layer's line_width/point_size fields without depending on the
 * rasterizer's own sub-pixel rounding convention.
 */
#define ODSY_REG_LINE_POINT_SIZE 0x0001084a
#define ODSY_REG_PATTERN_MODE 0x00010404
#define ODSY_MODE_POINT_SMOOTH (1u << 0)
#define ODSY_MODE_LINE_SMOOTH (1u << 1)









/* The plane row column x is lit yellow in, within rows y0 to y1, or -1. */

/*
 * One-pixel lines take the rule of SGI's simulator of the board: a pixel
 * per major-axis column whose centre lies between the ends, and a
 * minor-axis crossing exactly on a pixel edge in the lower pixel. A
 * horizontal line from window x 60.0 to 70.75 lights columns 60 to 70,
 * eleven pixels; OpenGL's diamond-exit rule leaves out column 70, whose
 * diamond holds the end. The probe window's transform turns y over, so
 * the second line, falling to the right in normalized coordinates, rises
 * at slope one half in window coordinates: it crosses a row edge exactly at
 * every other column centre, and each of those columns shares its row
 * with the column before; the diamond rule's perturbation, which follows
 * the slope, would lift it to the row above. A vertical line exactly on
 * the edge between columns 63 and 64 lights column 63.
 */





/*
 * Polygon offset: 0x0404 bit 7 is the fill-polygon GL_POLYGON_OFFSET_FILL
 * enable, and 0x0458 is a signed 25-bit count in bits 24:0 of steps of the
 * stored depth word. Two coplanar triangles under GL_LESS: without the offset
 * the second one's equal depth ties and loses; with a negative bias large
 * enough to be unambiguous, it wins.
 */
#define ODSY_MODE_OFFSET_FILL (1u << 7)
#define ODSY_REG_POLYGON_OFFSET 0x00010458
/* sextract32(word, 0, 25) == -2^22 steps: sixteen exponents' worth of word. */
#define ODSY_OFFSET_BIAS_NEG_QUARTER 0x01c00000

/* odsy_near_yellow's footprint, flattened to NDC z 0.0 (window depth 0.5). */


/*
 * The board's depth word: a
 * 6-bit exponent and an 18-bit mantissa, the value (1 + m / 2^18)
 * 2^(e - 31), here for 2S times the eye-linear fraction, truncated.
 */

/*
 * The clear z operand, a float, that stores as exactly @word: the value
 * of the middle of that word's cell, which has 20 significant bits.
 */

/*
 * 0x0458 counts steps of the stored depth word and adds them after the
 * encode (INFERRED): a triangle at depth word w with offset k stores w + k.
 * Against a clear 32 words nearer than the unoffset triangle, an offset of
 * -64 passes GL_LESS and +64 fails, at two depths (0.5 and 0.75) with the
 * same count; against one 96 nearer, -64 fails. A 25-bit field of -64
 * is 0x1ffffc0. OpenGL's bias scale of 2^-24 of window depth moves these
 * triangles by under a word at the first depth and so tells the two apart.
 */

/*
 * A clear above 2S stores the largest word, 0xffffff, as the encoder
 * saturates, one past the far plane's 0xfffffe: a triangle at the far
 * plane (NDC z 1, depth 2S) passes GL_LESS against it. A clear of 2S
 * stores the far word itself, which that triangle does not beat.
 */

/*
 * Clip box: 0x081d packs two inclusive, window-relative fields per word,
 * x_min/x_max then y_min/y_max, each 12 bits, y counted down from the
 * window's top row. It reaches the shared layer as glScissor, with
 * GL_SCISSOR_TEST left always on (there is no enable bit; the library always
 * sends the intersection it wants drawn). A full-window fill restricted to
 * the probe window's top eight rows paints only that band; any min > max
 * field, including the library's own 0x1000, 0x1000 words, clips every
 * fragment.
 */
#define ODSY_REG_CLIP_BOX 0x0001081d


/*
 * Two triangles spanning the probe window's full clip-space extent. The
 * clip-box test needs a vertex-based fill, not the family's own GL_RECT
 * (the screen-aligned-rectangle clear path, ODSY_GL_RECT): that op builds
 * its raster directly in absolute screen coordinates and is tested only
 * against this family's own clip rectangles (odyssey_gl_rect(),
 * sgi_soft_raster()'s SGI_RASTER_CLEAR case), never against the shared
 * per-fragment path, so it never consults the shared scissor box. A
 * triangle fill goes through sgi_soft_fragment_at() and does.
 */



/*
 * Clip planes: plane j is loaded at class 0x31 index 0x120 + 4j with
 * 0x908091bb and four eye-space floats, and 0x0405 bits 2:0 thermometer-code
 * how many of the loaded slots are tested (bit 2 set for n > 0). The probe
 * window's combined matrix is identity, so clip-space x is window-relative x
 * scaled to [-1, 1]; plane (1, 0, 0, 0) keeps only x >= 0, the window's right
 * half.
 */
#define ODSY_REG_TEX_MODE 0x00010405
#define ODSY_GL_CLIP_PLANE_LOAD 0x908091bb



/*
 * glVertex3i and glVertex3s send 0x8080cc02 and three raw signed integers.
 * Under a combined matrix that maps object x and y straight to window
 * pixels, the integer triangle (-100, 0) (60, 0) (-100, 120) covers window
 * pixel (10, 20) and not (100, 100). Read as unsigned, -100 would put two
 * corners past 4e9 and leave (10, 20) uncovered; read as floats, the
 * operands are denormals and draw nothing. A float triangle afterwards
 * still draws, so all three operands were consumed as data.
 */

/*
 * The record light.c selects: entries 0x5cb 0x5d8 0x5e5, one directional
 * light. The triangle is lit -- (1, 0.5, 0.25) where the normal faces the
 * light, 0.8 of it at the right corner, black edge-on -- the values the
 * offline replay of the capture draws. A lone 0x29 stream-entry change and a
 * light-colour load afterwards leave the program lit.
 */

/*
 * The library's other precompiled lit records with resident entries, each
 * with the list the library loads beside it (record, then the one-shot
 * routines). ivview selects record 9 for its headlight under
 * GL_NORMALIZE and perfly record 11. Each lights light.c's triangle as
 * record 3 does; an unrecognised program would draw it in the current
 * red.
 */

/*
 * Colour material (the class 0x35 word): light.c's lit record, whose front
 * diffuse material is (1, 0.5, 0.25), drawn under the current colour red.
 * The library's word for GL_FRONT, GL_AMBIENT_AND_DIFFUSE (3) lights the
 * triangle red; a back-only word (0x30) leaves the front material in charge,
 * and 0, sent when GL_COLOR_MATERIAL is disabled, restores it. Bits past the
 * eight the library uses are reported.
 */

/*
 * The integer colour words: glColor4ub as pointblank sends it, and one each
 * of the three-component unsigned short and four-component signed byte
 * forms, all with the component type in the word's low six bits and one raw
 * component a word. Under the unlit record each draws light.c's triangle in
 * its colour. Under light.c's lit record with colour material on the front
 * diffuse (0x35 value 2), glColor4ub's colour must reach the lighting: the
 * pastel red lights where the material's (1, 0.5, 0.25) would.
 */

/*
 * light.c's triangle lit under one normal sent before BEGIN, given as a
 * command word and its three operands, or under the current normal when
 * normal is NULL; returns the pixel inside it.
 */

/* Whether each 8-bit channel of a and b differs by at most one. */

/*
 * The integer normal words decode by the GL library's rules -- byte
 * (2v + 1) / 255, short (2v + 1) / 65535, int (2v + 1) / (2^32 - 2560) --
 * over the whole signed operand word, and the model lights the normalised
 * result. The byte form's zero components decode to 1/255, so its +z normal
 * is slightly off axis and lands within one unit.
 * Each integer normal follows a float one that lights visibly differently,
 * so a model that accepted a word but kept the previous normal fails. A
 * model that read the operands as floats (0x7fffffff is a NaN), read
 * 0xffffff81 as an unsigned byte (0x81 decodes positive), or truncated the
 * byte operand 0x100 to eight bits (zero, decoding to 1/255 on every axis)
 * lights differently too.
 */

/*
 * The unlit record every probe starts with, 0x0d6 0x0e0 0x0ea: the same
 * triangle takes the current colour, red, not the lit values.
 */

/*
 * light2.c's assembled program list (head 0x290: infinite viewer, first
 * light directional) and its light, material and light-model words: light 0
 * directional with ambient, diffuse and specular; light 1 a positional,
 * attenuated spot whose 45 degree cone misses every vertex of the probe's
 * triangle; specular, emission and shininess 10 in the material.
 */


/*
 * light2.c's assembled list, 0x2a and 0x2c the terminator: head 0x290 (lit,
 * infinite viewer), a positional attenuated second light, one-sided finish.
 * Its lights: 0 directional with ambient, diffuse and specular; 1 a
 * positional spot whose cone misses every vertex; a light-model ambient, and
 * a material with specular, emission and shininess 10. The triangle matches
 * the offline replay's frame. Then light 1's colours zeroed and record 0x5cb
 * again, as after glDisable(GL_LIGHT1): the same colours, light 1 having
 * added nothing.
 */

/*
 * The IRIX 6.5.9 to 6.5.27 GL libraries number every routine from 891 on
 * 99 lower, their program image having no spot routine. light.c's record
 * and light2.c's assembled list in that numbering light the triangle as
 * their 6.5.30 forms do.
 */

/*
 * Light 1's own record, pushed after odsy_light2_data to override it:
 * the selector and header of ODSY_GL_LIGHT_VEC_LOAD, then sixteen floats
 * in the ODSY_LIGHT_POS/HALF/ATTEN/SPOT_DIR/SPOT_COS/SPOT_EXP layout
 * documented in hw/misc/sgi-odyssey.c, followed by ODSY_GL_LIGHT_COLOUR_LOAD.
 * Position, attenuation and spot direction match light2.c's own light 1;
 * the cutoff word (ODSY_LIGHT_SPOT_COS, minus the cosine) is 1, a 180
 * degree cutoff and so no spot, and the diffuse colour is raised to
 * (1, 1, 1, 1).
 */

/*
 * The same light's vector record with its original, narrow cutoff
 * (ODSY_LIGHT_SPOT_COS is minus the cosine of about 45 degrees), pushed
 * to restore it.
 */

/*
 * The local viewer: light2.c's list with head 0x281 (local viewer, first
 * light directional) in place of 0x290, so the half vector is
 * normalize(L + normalize(-eye)) rather than L + (0, 0, 1). The expected
 * pixels are SPEC-DERIVED and HARDWARE-UNVERIFIED: no capture used a local
 * viewer. They come from the offline replay extended with the local half
 * vector, whose vertex colours (0.776, 0.332, 0.160), (0.826, 0.354, 0.170)
 * and (0.380, 0.156, 0.083) equal an independent evaluation of OpenGL
 * 1.2.1 equation 2.5 from light2.c's parameters. The first two differ
 * from the infinite viewer's (212, 102, 59) and (208, 98, 55); the apex,
 * edge-on to light 0, has no specular term either way.
 */

/*
 * A positional light that reaches its vertices: light2.c's light 1 with its
 * cutoff word (float 13, minus the cosine) set to 1, a 180 degree cutoff and
 * so no spot, and its diffuse raised to (1, 1, 1), so the attenuation
 * 1 / (1 + 0.5 d + 0.25 d^2) and L = P - eye decide the colour. The expected
 * pixels are SPEC-DERIVED and HARDWARE-UNVERIFIED: they come from the
 * offline replay on these words, whose vertex colours (0.918, 0.445,
 * 0.252), (0.943, 0.431, 0.223) and (0.437, 0.185, 0.097) equal an
 * independent evaluation of OpenGL 1.2.1 equation 2.5 with the same
 * change. Then the probe's 45 degree cutoff again: the cone misses every
 * vertex and the pixels are light2.c's own, which proves the cone test.
 */

/*
 * The positional setup above, light 1 reaching every vertex, so a vertex's
 * colour depends on where it is: attenuation and L = P - eye both follow it.
 */


/*
 * Draw that triangle smooth under a +z normal, its three vertices given as
 * the word and operands in v (four words each, or three when stride is 3),
 * and read back odsy_lower_left_pixels.
 */

/*
 * A lit integer 3D vertex lights where it is drawn: glVertex3i's triangle
 * under the positional light takes exactly the colours of the same
 * triangle sent as floats. Read as float bits, -1 would be a NaN and 1 a
 * denormal, so attenuation and the light direction would come out wrong.
 * The first two sampled pixels differ, so the position matters here.
 */

/*
 * The same for the 2D integer word GL triangles use: glVertex2i's triangle
 * under the positional light matches the glVertex2f one pixel for pixel.
 */

/*
 * Lighting takes its eye position from the model-view (slot 0x24), which no
 * longer moves the geometry. The positional setup above under a model-view
 * translating by (1, 1, 2): the triangle stays where the combined matrix
 * puts it, and vertex 0, now at eye (0.25, 0.25, 2) nearer the light at
 * (1, 2, 3), lights (0.979, 0.475, 0.267) instead of (0.918, 0.445,
 * 0.252), that is (250, 121, 68) rather than (234, 113, 64). SPEC-DERIVED:
 * OpenGL 1.2.1 equation 2.5 on light2.c's parameters with the same change,
 * evaluated offline, not from a capture. The pixel sampled lies one row
 * inside vertex 0, so each channel is allowed one step of interpolation.
 */


/*
 * The once-only stage reports: an assembled lit list with the given
 * routines lights light.c's triangle as usual and reports its stage exactly
 * once, whatever the program is set again.
 */

/* Two-sided: the 0x3e5 and 0x415 finishes and the 0x49f end. */

/* Texture coordinates: the 0x91 fragment. */

/* The texture-mode finish: 0x3da and 0x40b. */

/*
 * The assembled unlit list, head 0x4ae then 0x4c0: drawn in the current
 * colour, and not reported, since unlit is its correct rendering.
 */

/* The recognised unlit record reports unsupported clip planes once. */

/*
 * A program the model does not recognise draws unlit and is reported once
 * with its entries; the same program again is not reported again.
 */

/*
 * The context save. At a context switch the board writes the outgoing
 * context's current colour and index into the hardware shadow page named by
 * 0x4004/0x400c, before the completion word, and the kernel replays each
 * saved word from the page at the next switch-in with the operand count its
 * bits 13:10 give. The model saves the last index and colour command words
 * with their raw operands, an approximation of the unknown physical encoding.
 * The page starts as the kernel's template -- its words 0xce80c406 and
 * 0xc580cc0d, zero colour and index -- except that the pipe state is
 * non-idle, so an idle reading proves the board wrote it.
 */
#define ODSY_SHADOW_PAGE 0xb70000
#define ODSY_HW_PIPE_STATE 0x80
#define ODSY_HW_INDEX_WORD 0x240
#define ODSY_HW_COLOUR_WORD 0x250
#define ODSY_HW_INDEX_OPERANDS 0x800
#define ODSY_HW_COLOUR_OPERANDS 0x840
#define ODSY_GL_COLOR_INDEX_USER 0xc580c406
#define ODSY_GL_REPLAY_INDEX 0xce80c406
/* Three signed integers, decoded as ((float)v * 2 + 1) / (2^32 - 2304). */
#define ODSY_GL_COLOR_3I 0xc580cc0d
#define ODSY_I32_ONE 0x7fffffff
/* Switch to context 1: (7 << 40) | (1 << 16) | valid. */
#define ODSY_CTX_SWITCH_TO_1 UINT64_C(0x0000070000010001)


/* The probe's triangle's vertices without a colour word of its own. */



/* Original raw sentinels, including signed zero, NaNs and infinities. */







/* Ring 3 slot 0 of the snapshot page: the word and three operands. */

/*
 * The save writes the normal record's own word and raw operands to ring 3
 * slot 0, not the float word with converted values, and the reset default
 * 0xc180cc19 0 0 1.0 when no normal was set. Replaying that ring entry on
 * the kernel port after another client's normal restores the lit colour.
 */

/* One raw subsection round trip and one absent-subsection default load. */



/*
 * The retained index and colour records migrate with their raw words: a save
 * on the destination writes the source client's three-int colour and float
 * index, not reset defaults or the destination's own live values. A source
 * still at its defaults replaces the destination's records with them.
 */

/* Literal public 4F setters; response layout is the existing model encoding. */






/*
 * An integer texture coordinate is a current-value record like the float
 * ones: the query answers 0xc380c41e and its integer as sent, so the
 * kernel can replay it. Refusing it left the snapshot unanswered, and the
 * guest waited on it for good.
 */













/*
 * One client sets red and index 5; the switch saves them. Another client
 * sets green. The kernel's replay, read back from the page, restores red,
 * so a triangle drawn with no colour word of its own is red, not green.
 */

/*
 * An idle save writes type 0xf. An open triangle writes the reviewed state
 * word and raw held vertices. A shadow snapshot leaves the assembler open,
 * so the third vertex still completes the triangle without replay words.
 */




/*
 * Every descriptor an open-primitive save writes must select, for each
 * attribute the IRIX 6.5.30 IP30 kernel replays (1 to 12 and 14 to 18, read
 * from its disassembly), a ring word the kernel accepts: one with operands,
 * or an edge-flag word. Attributes 5 and 6 carry no model record, so their
 * selectors must keep slot 0, where the kernel's template words stay. A
 * triangle strip interrupted after two vertices is perfly's case: selecting
 * the second vertex's or the current slot made the kernel log an illegal
 * restore command for both attributes.
 */



/*
 * Bit 11 of an open triangle strip's pipe state says its next triangle is
 * odd: set after 3 and 5 vertices, clear after 2 and 4. The GL library's
 * near-plane workaround reads it to replay the held vertices in order.
 */





/*
 * The kernel's context swap in the order the IRIX 6.5.30 kernel sends it
 * (disassembly of its swap): the switch store, the drop of the outgoing
 * primitive (0x10444 with operand 0, 0x10850 with 0x7f00f), then the raster
 * restore, here the owner's polygon mode FILL and line and point size 1. The
 * model holds an open GL_POLYGON across the drop
 * (context-switch-polygon-assembly), so the restored registers arrive while
 * it is still open. They are taken as the board's registers, not reported
 * as GL calls inside glBegin, and the polygon still fills when it ends.
 */


/*
 * The window restore. The GL library overrides the window on the user port
 * to render into an off-screen object, then sends the bare word 0x90008116
 * before its next screen draw. The override is real: a clear after it
 * lands at the screen origin. After 0x90008116 the kernel's committed
 * window is back and the same clear lands in the probe window (the restore
 * is inferred).
 */
#define ODSY_CMD_WINDOW_RESTORE 0x90008116



/*
 * The kernel's off-screen tail. For a context drawing off-screen, the
 * kernel's window push ends with 0x841 (0, 0), the full-range 0x204b and a
 * zero 0x840 instead of 0x90008116. The library's later restore must bring
 * back the window pushed just before that tail, so its clear lands in the
 * probe window, not at the screen origin. A kernel window that really is at
 * (0, 0), with ordinary rectangles, is still committed: the same restore
 * then puts the clear at the screen origin.
 */


/*
 * The tail's pending origin across migration. Saved between the tail's
 * 0x841 and its 0x204b, the destination still recognises the 0x204b as the
 * tail and the restore brings back the probe window. Loaded from a source
 * with nothing pending, a destination that had a 0x841 pending of its own
 * drops it: the following off-screen 0x204b commits nothing old, and the
 * restore keeps the source's window at (0, 0).
 */




/*
 * Texture uploads. The GL library overrides the window to (0, 0), selects
 * the texture level's board-memory object with 0x1017 (base in 16-byte
 * units, row length in 16-texel units, an 0x08... format word) and sends a
 * BEGIN-0xa image whose header's low byte gives the texel layout. The
 * texels land in the object, not on the screen, and 0x90008116 then
 * restores the kernel's window. The 0x1453 and 0x081d words are opaque to
 * the model; both are among the words each textured draw or upload also
 * pushes, and their contents are unknown.
 */



/* The upload's end and the screen select a draw after it sends. */

/* One row-group of an 8-texel row: its header, tail and burst. */


/* The screen corner and the window stay as they were: nothing drew there. */

/*
 * The 8x8 GL_LUMINANCE texture of the probe's phase H, texel (x, y) =
 * 4 (x + 8 y), one byte a texel in two-word rows: the object at 0x16b000
 * holds each texel as its byte in every colour channel.
 */

/*
 * The 8x8 GL_RGB texture of phase G, texel (x, y) = (32 x, 32 y, 128), three
 * packed bytes a texel in six-word rows, into the object at 0x16ad00 (two
 * width units, 32 texels a row) with alpha 255.
 */

/* tex.c's 64x64 RGBA texel: (4 x, 4 y, the 8x8-cell checker, 255). */

/*
 * The 64x64 GL_RGBA texture of phase A: one 0xRRGGBBAA word a texel, 256
 * sixteen-word bursts under the tag the X server's 0x00RRGGBB icons use.
 * The object at 0x16a800 holds the words as sent; the screen corner the
 * model used to paint them on stays clear.
 */

/*
 * A 256x256 texture goes by DMA: the header caught at the kernel's push
 * names the level-0 object 0x16a800, 0x10 width units, rows of 1024 bytes
 * and source format 0x4b. One entry over two rows of (x, y, x ^ y, 255)
 * lands in the object; the screen is unchanged and, with bit 31 of word 7
 * clear, no DMA-done interrupt is sent.
 */

/*
 * buttonfly's label texture: a 256x256 luminance-alpha image by DMA, two
 * bytes a pixel (size index 0) under source format 0x48, with header words
 * 4 and 7 as the guest sent them. Each (L, A) pair lands as one texel word
 * (L, L, L, A). Before, the two-byte size was refused and the object stayed
 * empty, so the label drew as solid blocks.
 */

/*
 * One two-texel DMA row of a 12-bit texture source into the object at base:
 * word 7 carries the source code and its size index (bits 18:16).
 */

/*
 * The same format and type decode serves a texture object's DMA upload
 * (word 0 names the object). Pairs the 12-bit probe codes do not cover,
 * four-byte components, packed types, single channels and BGRA, store the
 * decoded texel with its alpha, as the sentinel write does.
 */

/*
 * The GL library's uploads into a 12-bit texture, from a guest probe that
 * sent distinct component values under each internal format, source format
 * and type. The code names the components in the source's order (0x62 L,
 * 0x68 L A, 0x69 R G B, 0x6b R G B A, 0x6c A B G R); the size index says
 * whether each is a byte (3, 4) or a big-endian 16-bit word (2, 4, 6, 8
 * bytes a pixel). 16-bit components keep their high byte, rounded. Before
 * these codes were read, every one but the byte-sized 0x6b was dropped or
 * laid out as an X server 0x00RRGGBB word.
 */

/*
 * The same sources as pixel bursts: 0x62 two 16-bit luminances a word and
 * 0x68 a 16-bit luminance-alpha pair a word under tag format 0x10; 0x69 and
 * 0x6c as a stream of 16-bit halves under 0x12, 0x69's three halves a
 * pixel straddling words. Last, distort's row ending: a four-word group
 * carries the row's last two 16-bit ABGR pixels, and the next row's burst
 * follows with no header of its own and must still land.
 */

/* One RGBA8 texel by DMA at (x, y) of the object at base, units wide. */

/* The model's object table size (SGI_ODYSSEY_OBJECTS), a model policy. */
#define ODSY_TEST_OBJECTS 16384

/* Select (create) the object at base, units 16-texel units wide. */

/*
 * The table holds 4096 objects and the first is still found: selecting it
 * again returns the same object and its texel, so the object count does not
 * move. Model policy; the 1024
 * table forgot the first object after the 1025th select.
 */

/*
 * The capacity is 16384 and not less or more: with that many objects the
 * first (the least recently selected) still reads its texel, and the 16385th
 * select forgets it and takes its slot.
 */

/*
 * The object store recycles. Two 4096-texel-wide objects of 3000 rows
 * take most of the 128 MiB store; reshaping the first leaves its rows
 * behind as a hole that a third such object reclaims without losing the
 * second. A fourth, larger object then forgets the least recently selected
 * object (the second) and keeps the rest. Then more objects than the table
 * holds: the oldest is forgotten and the newest still lands. Both kinds of
 * forgetting are reported once, naming the object. Before, the
 * 64-entry table dropped every later object and the 16 MiB store refused
 * the first large one.
 */

/*
 * Growing an object that is not last in a full store forgets only what the
 * new size needs. Two 3000-row objects fill most of the store; growing the
 * first to 4000 rows fits beside the second once the store is packed with
 * the first last, so the second survives and the first keeps its rows.
 * Before, each round packed the store and then forgot the second anyway.
 */

/*
 * The first object the table forgets is named in the log (-d unimp). Start a
 * board that writes it to a fresh file, and return the path in *log_path.
 */

/* Fill the table past the textured object: ODSY_TEST_OBJECTS - 1 more. */

/*
 * Assert that the board's log, once it has quit, names base as the object
 * the full table forgot, and not other.
 */



/*
 * Sampling is not use. A 2x2 texture is uploaded first, then the table is
 * filled, and the texture is drawn many times with no further upload. One
 * more object then forgets the texture, the least recently selected, and
 * not the next-oldest. Model policy; it fails on a model where a draw
 * refreshes the object it samples.
 */

/*
 * An upload refreshes recency. With the table full, the oldest object is
 * uploaded to again, so one more object forgets the second-oldest and the
 * uploaded one keeps its texels. It fails on a model that ranks by creation
 * order.
 */

/*
 * Packing a store of many objects keeps every one of them intact. 16382
 * one-row objects sit low in the store, a large object (4096 wide, 8000
 * rows) follows, then one more small object, so the large one is not last
 * and its growth to 8100 rows does not fit at the end. Every third of the
 * first 1500 small objects was reshaped first, so the store has holes and
 * its objects are out of index order. The store is packed with the large
 * one last, forgetting nothing: each object still reads its texel and the
 * large object keeps its rows and gains the new ones.
 */

/*
 * A plain 2D RGBA level of width x height at base, rows units 16-texel units
 * wide: clamp to edge, nearest, replace.
 */

/* Draw the level's column 0 at row, which texture_adapter_point() samples. */

/*
 * A partly written ordinary 2D level is present. The 512x256 level's object
 * holds 200 rows: the object grows to the level's height, row 199 reads its
 * texel, and rows nobody wrote read 0. Model policy. It fails on a model
 * that takes the 200-row
 * object as a missing level, which draws untextured.
 */

/*
 * A level whose object holds no rows stays missing and draws untextured; one
 * written row makes it present, grown to the level's height. Model policy
 * (model policy): the hardware is unknown.
 */

/*
 * A draw that grows a partly written level does not select it. The 512x256
 * level holds 200 rows and is uploaded first, so it is the oldest; the table
 * is filled, the level is drawn (which grows it) and one more object forgets
 * the level, not the next-oldest.
 */

/* Save a board to a file and return the stream's size in bytes. */

/*
 * A save carries only the used part of the 128 MiB object store, and the
 * objects come back whole: a board holding 48 MiB more of objects saves a
 * stream about that much longer. Before, every save carried the whole
 * store, so the two streams were the same length.
 */

/*
 * The textured draw after an upload (phase H's words): the state words are
 * accepted, the draw lands inside the probe window after 0x90008116, not at
 * the screen origin the upload's override named, and -- until the shared
 * rasterizer samples -- it is drawn in the current colour and reported once.
 */

/*
 * The 0x0452 colour write mask per channel: bit 20 red, 21 green, 22 blue,
 * 23 alpha (the GL library's glColorMask). Under glColorMask(GL_TRUE, GL_FALSE,
 * GL_TRUE, GL_TRUE), 0x00d00000, a red triangle over a cyan window keeps the
 * plane's green: the pixel becomes yellow, not red. The rectangle takes the
 * same mask.
 */

/*
 * GL_DITHER is 0x0404 bit 18. With the bit clear a mid-grey triangle (0.5,
 * 127.5 a channel) is one value over an aligned 4x4 block, and nothing is
 * reported. With it set the model draws the same, undithered, and reports
 * that once however many draws follow: the report proves the bit reaches the
 * device state and follows 0x0404.
 *
 * Waiting on the shared dither rule (not asserted yet): with bit 18 set,
 * exactly 8 of the block's 16 channels are 128 and 8 are 127 under the 4x4
 * Bayer matrix; count, not positions, since the matrix's anchor is unknown.
 */
/* Draw the grey triangle under 0x0404 = mode and return the -d unimp log. */


/*
 * Colour resolves at scanout. The plane keeps the index or RGB the guest
 * drew; what the display shows follows the pixel's drawable, that drawable's
 * display mode and the lookup RAM as they stand now. Each test names a pixel
 * the old paint-time resolution gets wrong.
 */


#define ODSY_DISPMODE_GROUP18_CI 0x004b5f20u
#define ODSY_SHOWN_BLACK 0x000000ffu

/*
 * The X server's blank zeroes colormap group 17; a pixel painted during the
 * blank must come back when the unblank reloads it. Paint-time resolution
 * left it black: that is the captured desktop.
 */

/*
 * The X server's colormap install rewrites the drawable's display mode;
 * the drawable's pixels change colour with no repaint.
 */

/*
 * An RGB pixel passes through the gamma table at 0x1a00, which the RGB
 * display modes name as their group (26): zeroing the table blackens it,
 * reloading brings it back.
 */

/*
 * A narrow TrueColor visual's display mode shows only the top bits of each
 * channel byte, repeated to full scale: under the 12-bit visual's mode a
 * window filled with 0x50 0x80 0xa0 shows what the 24-bit mode shows for
 * 0x55 0x88 0xaa, the colour its client means by those bytes, and under the
 * 15-bit visual's mode what it shows for 0x52 0x84 0xa5. The planes keep the
 * bytes drawn.
 */
#define ODSY_DISPMODE_RGB12 0x004b59a6u
#define ODSY_DISPMODE_RGB15 0x009657a7u



/* Paint first, program the drawable and colormap after: the colour shows. */

/*
 * Colour-index OpenGL. A context in index mode -- colour-mode words 0x22 = 1
 * and 0x23 = 3 -- draws its current index, not an RGB colour: the plane keeps
 * the raw index and the display resolves it through the window's drawable,
 * here drawable 24 whose display mode names group 18 (lookup RAM 0x1200).
 * glClearIndex travels as the rectangle's first float, glIndexi as
 * 0xc580c406, glIndexf as 0xc580c407 with a float, and the kernel's replay
 * forms as 0xce80c406 and 0xce80c407. Back in RGBA mode the same triangle
 * stores its RGB colour.
 */
#define ODSY_GL_MODE_INDEX_A 0x22008001u
#define ODSY_GL_MODE_INDEX_B 0x23008003u
#define ODSY_GL_MODE_RGBA_A 0x22008000u
#define ODSY_GL_MODE_RGBA_B 0x23008002u
#define ODSY_GL_INDEX_F 0xc580c407u
#define ODSY_GL_REPLAY_INDEX_F 0xce80c407u
#define ODSY_GL_INDEX_MODE_COLOR_3F 0xce80cc0eu

/* Lookup-RAM entry for index i of the test palette, and what it shows. */


/* The probe's triangle's three vertices, with no colour word before them. */

/* The x-mesa-fallbacks-* counters, one per refusal reason. */



/*
 * The probe window's plane pixels after an RGBA triangle, and after a
 * colour-index triangle over it. With x-mesa-renderer=on, @mesa says the
 * renderer exists; it refuses both draws, the RGBA one because the board's
 * snap and colour store differ from Mesa's ("rules", or "host-driver" first
 * off the reference llvmpipe build), so each is drawn on the scalar path.
 */

/*
 * Per-draw fallback: with the Mesa renderer on, a draw it refuses is drawn
 * on the scalar path inside the same callback, so the frame is the one a
 * scalar-only board draws, pixel for pixel, and the refusal is counted.
 */

/*
 * A colour-index context that never sets an index draws GL vertices in
 * index 1, GL's initial index, which is also what the save writes and a
 * replay restores: the never-set draw, the draw after 0xc580c406 1 and the
 * draw after replaying the reset snapshot's index all agree, and index 0
 * differs.
 */

/*
 * The overlay. The X server's writes to the id-plane destination reach the
 * id byte under drawing mask 0x3 -- the main id in bits 7:3, the overlay id
 * in bits 2:0 -- and the overlay pixel byte under mask 0xc. Scanout shows
 * overlay colormap entry 256 * group + pixel where the pixel's overlay id
 * has an enabled mode at backend entry 0x2920 + id (group in bits 7:3, as
 * flight's 0xb1 names group 22) and the overlay pixel is not zero; the main
 * planes show elsewhere. An overlay GL context's colour-index clear to the
 * same destination, bound as its draw drawable, fills the overlay byte and
 * leaves the colour buffers and the id byte alone.
 */




/*
 * A GL draw at the id-plane destination that the model refuses -- an index
 * draw to the id byte, or any RGBA draw -- stores nothing and is reported
 * once, however many draws follow. The report comes from the draw, before
 * any pixel, so the store hooks only store.
 */


/*
 * An id-plane write whose drawing mask selects neither the id byte (buffer
 * 0) nor the overlay byte (buffer 1) changes nothing and is reported once.
 */

/*
 * 4Dwm's menus are windows in the overlay visual: id 5 with mode 0xb1 here,
 * over a background of overlay pixel 0x30.
 */

/* An X server destination select of the id planes with third word value. */

/*
 * A one-bit glyph at (100, 100) in index 2: its set bit shows the overlay
 * entry 2, its clear bits keep the background, and the colour buffers and
 * the id byte are untouched.
 */

/*
 * The X server draws a menu's text as pattern quads, its bevels as lines
 * and its cascade arrows as index images, at the id-plane destination under
 * drawing mask 0xc and plane mask 0xff. Each must land in the overlay byte
 * over the menu's background and leave the colour buffers alone.
 */

/*
 * The X server sets bit 29 of a 0x1017 select's third word only when the GC
 * function does not read the destination, and bit 23 in the select that
 * follows a select of word 0. Neither names a buffer. 4Dwm's menu text
 * arrives under 0x00080080 and lands in the overlay as under 0x20080080;
 * selecting the colour buffer or the id planes with either bit, or a word
 * of 0, makes no off-screen object, while a texture select still does.
 */


#define ODSY_ID_PLANE_BASE 0x142000
/* The boot size, not the plane size. */
#define ODSY_TEST_WIDTH 1280
#define ODSY_TEST_HEIGHT 1024

/*
 * Rectangle copies inside the id and overlay plane. The X server's tiled fill
 * sends 0x2031 copies with both base words at the id-plane base under the
 * id-plane destination select; the board performs them in the overlay byte
 * (drawing mask 0xc) or the id byte (0x3) under the plane mask, leaving colour
 * alone. That routing is INFERRED, and the overlap staging is model policy.
 */



/* Drawing mask, plane mask and a 0x1017 select naming base with word. */

/* A 0x2031 copy block with word 0 base0 and word 5 base5. */


/* Case 1: the routing, and the id byte under drawing mask 0x3. */

/* The copy reaches the scanout: the replica shows through the overlay. */

/*
 * Case 2, MODEL POLICY ONLY: an overlapping copy reads the source as it was
 * before the copy. The hardware's overlap is unknown.
 */

/* Case 3, and the sheet's 0x07 control: only the plane mask's bits change. */

/* Case 4: which byte a drawing mask selects, and a mask selecting neither. */

/* Case 5: only both bases at the id base under the id select are routed. */

/*
 * The base compared is the one the last id-plane select named, not a fixed
 * value, and a mask naming both buffers copies both bytes (UNKNOWN; model
 * policy).
 */

/* Case 6: the plane bounds clip both the read and the write. */

/*
 * The 0x840 drawable-id test. When a window's visible region needs more than
 * four rectangles, the X server sends its bounding rectangle alone and the
 * kernel enables the test in 0x840's second operand: bit 16 on, the id mask
 * in bits 15:8 (0xf8 for the main id) and the window's id in bits 7:0
 * (id << 3). Writes then land only where the id byte matches. Here the probe
 * window has id 25 and a window with id 3 covers part of it; the clear
 * spans the probe window's whole rectangle but leaves the other window's
 * pixels alone. With bit 16 clear nothing is tested, whatever else the word
 * holds; the low-field form (mask 0x07) compares only the id's low field.
 */
#define ODSY_ID_COMPARE_ON 0x00010000u
#define ODSY_ID_COMPARE_MAIN(id) (ODSY_ID_COMPARE_ON | 0xf800u | ((id) << 3))


/* The probe window, id 25, under an id-3 window at [300, 340) x [320, 350). */




/*
 * The 2D fills apply the window's pixel rules a row at a time, so pin them
 * where a row walk could go wrong: clip rectangles that overlap, touch or
 * stand apart, the id test inside them, and a logical operation that would
 * show a pixel painted twice. XOR over an overlap must still flip a pixel
 * once. The expected image is computed here from the rules, pixel by pixel.
 * A copy along its own row must read each pixel before it is overwritten.
 */
#define FILL_RUNS_X 100
#define FILL_RUNS_Y 100
#define FILL_RUNS_W 64
#define FILL_RUNS_H 32


/* Rows that cross each rectangle's edges, for the slower id-plane probe. */



















/*
 * The texels are the public probe's authored 4x4x4 grid. Their placement,
 * level_base + (15 + z) * 0x400, is a bounded policy for this captured stored
 * RGBA8, border-one, 2x2x2 profile: it approximates software writes seen in
 * Octane2 V12 model traces at the level bases 0x16a800 and 0x16b800. Physical
 * V12 texture layout is unqualified.
 */
#define PUBLIC_VOLUME_STRIDE 0x400
/* Each slice's upload box starts at (15, 15) inside its object. */
#define PUBLIC_VOLUME_BOX 15
#define PUBLIC_VOLUME_FIRST_BASE 0x16a800
#define PUBLIC_VOLUME_SECOND_BASE 0x16b800


/* The captured stored-border sampler and level words, nearest filter. */

/* Word 4 as the library builds it: front, drawable, depth code 3, size. */

/* The same with word 4's two field codes, bits 23:20 and 27:24. */

/* Word 7 for a board-to-host read of the given host bytes a pixel. */


/*
 * Colour-index reads follow the same table: class 0 (code 0 or 1) is
 * COLOR_INDEX/UNSIGNED_BYTE for an eight-bit window and class 1 code 14 is
 * COLOR_INDEX/UNSIGNED_SHORT for a 12-bit one, two big-endian bytes. The
 * index comes from the plane word where scanout takes an index: group 17
 * here for eight bits, group 0 for 12. A word that does not fit the
 * window's width, or a pixel under an RGB mode, is refused and writes
 * nothing.
 */

/*
 * A pair the table does not name leaves the host bytes alone: a code past
 * a class's last, a class no visual has, the pixel classes the library
 * refuses (14 and 15), and a listed code asked for at another size.
 */

/*
 * Class 0 code 0 and class 2 code 2 are colour index and BGRA bytes in the
 * read table and also a stencil byte and a 32-bit depth word. Word 4's field
 * codes (bits 23:20 and 27:24) tell them apart: depth and stencil send (0, 0)
 * or (4, 0), BGRA (2, 2), (3, 2), (6, 2), (7, 3) or (2, 0); an eight-bit
 * colour index is class 0 code 1 and not a shared row. Each case reads one
 * window, here an RGB-mode one holding colour 0x0000007b, with the headers
 * listed here, so a model that told them apart by the window's mode would
 * answer every one alike. A stencil stencil header of (0, 0) is also a
 * storage-0 index read, which only word 2 separates, so it is reported. A pair
 * not listed here is reported too.
 */


/*
 * Depth and stencil DMA. The write is the draw sentinel with word 7's format
 * code 0 and type code 4, four bytes a pixel. Register 0x0452 chooses the
 * plane, not word 4's size field (which these headers still set, as a header
 * always has one); the read is class 1 code 0 (16-bit depth), class 2 code 2
 * (32-bit depth) or class 0 code 0 (stencil byte).
 */
#define RB_ZS_DEPTH_WRITE 0x80033000u
#define RB_ZS_STENCIL_WRITE 0x80031000u
#define RB_ZS_X 0x40
#define RB_ZS_Y 0x3f
/* Register 0x0452: the depth write enable alone, the stencil mask alone. */
#define RB_ZS_DEPTH_ONLY (1u << 24)
#define RB_ZS_STENCIL_ONLY (0xffu << 12)


/* Read w x h pixels of the given class and code into out, bytes a pixel. */

/*
 * A depth rectangle written and read back, both forms. Only the low 24 bits
 * of a word are depth, so the byte above them is dropped; the 16-bit form
 * is the word's top 16 bits of those 24. A 2x2 box checks that rows come
 * back in the order they went, and that a neighbouring pixel is untouched
 * (the plane starts at the far word, 0xffffff).
 */

/*
 * A stencil rectangle written and read back over an RGB window, read as
 * class 0 code 0 with field codes (4, 0). A written word keeps bits 23:16
 * (the index). MODEL CHOICE: where the board keeps the stencil byte in a stored
 * pixel is unknown, so the model keeps it in a plane of its own. The test
 * pins that choice: a stencil write leaves the colour and the depth word alone
 * (including the byte above a depth's 24 bits), and a depth write leaves
 * the stencil alone. A model that kept stencil in depth bits 31:24 would
 * change one of them.
 */

/*
 * Three DMA write behaviours that are model choices, pinned as they stand.
 * The writes go through the same pixel test as a GL fragment, so a clip
 * rectangle that leaves the pixel out, or a window-ID compare it fails,
 * stores nothing. And a depth write is always the 24-bit form, so a
 * 16-bit-form word, as an RGBA 12/12/12/12 window's library would send, is
 * stored as a 24-bit word and the 16-bit read (word >> 8) returns near
 * zero: the round trip is broken for that visual. What the board does is
 * unknown, so each is a MODEL CHOICE.
 */

/*
 * A format-0 type-4 write takes its plane from register 0x0452 when the pixels
 * arrive, and word 4's size field has no say. Bit 24 enables depth; the
 * stencil byte is (index & mask) | (old & ~mask) under bits 19:12, the index
 * being word bits 23:16. Depth with mask 0 leaves stencil alone; a partial
 * mask keeps the old bits the mask clears; with bit 24 clear a stencil write
 * leaves depth alone, whichever size field the header carries; with both clear
 * nothing is stored; with both set one word takes both planes. Whether the
 * depth and stencil test bits gate such a write is unknown and not modelled.
 */

/*
 * The depth word on readback is the one the rasterizer stored: a clear of
 * 2S (ODSY_DEPTH_2S) is 0xfffffe, and a clear whose cell is word 0x7a1234
 * comes back as that word, in the 32-bit form with its top byte zero and in
 * the 16-bit form as its top 16 bits.
 */

/*
 * Every refusal writes nothing to the guest, creates no board-memory
 * object, still raises DMA-done when bit 31 asks for it (no completion
 * record carries a status, and the kernel's own fence ends its wait
 * anyway), and is reported once however often it recurs. The draw sentinel
 * is read like the read sentinel and reported once as never captured; an
 * upload naming a sentinel is reported and not performed.
 */

/*
 * The display back end's hardware cursor (hw/misc/sgi-odyssey.c). The test
 * glyph's top row is values 1, 2, 0, 1 in columns 0 to 3, and its plane is 3
 * under columns 0 to 2 and 0 from column 3 on, so along that row the cursor
 * shows colour word 1, word 2, word 0, then nothing over a glyph value of 1.
 * Word 1 holds a ten-bit green of 0x2c4, which shows as its top eight bits,
 * 0xb1; its low eight bits, 0xc4, would tell a wrong truncation apart.
 */
#define ODSY_CURSOR_GLYPH 0x2500
#define ODSY_CURSOR_POSITION 0x2580
#define ODSY_CURSOR_CONTROL 0x2581
#define ODSY_CURSOR_COLOURS 0x2590
#define ODSY_CURSOR_PLANE 0x25c0
#define ODSY_CURSOR_WORD0_RGB 0xff0000u
#define ODSY_CURSOR_WORD1_RGB 0x00b100u
#define ODSY_CURSOR_WORD2_RGB 0x0000ffu
#define ODSY_CURSOR_BACKGROUND 0x406080ffu


/* What a cursor entry reads back at the back end's read window. */

/*
 * An RGB screen with a known colour over the corner the cursor uses, the
 * test glyph, plane and colours, and the cursor at (x, y), still off.
 */

/* The background as it shows, before any cursor is drawn over it. */

/*
 * Plane 3 shows glyph value k in colour word k and glyph 0 in word 0; plane
 * 0 is transparent whatever the glyph, the model's reading 1. The cursor is
 * drawn after colour resolution, and every entry reads back as written.
 */

/*
 * The position is the glyph's top-left pixel, read as signed 16-bit
 * components and clipped to the raster. A move repaints the old place.
 */

/*
 * The cursor request writes the position, x << 16 | y with the hotspot
 * already taken off, through a type 7 header (bit 30 set) when it defers
 * it, and a type 3 header otherwise; both move the cursor. A deferred
 * position flushed when control bit 5 changes arrives as four records: the
 * control word with bit 1 clear, then with the new bit 5, then the
 * position, then the control word with bit 0 clear. Each applies in turn,
 * so the cursor ends hidden on the second channel, and every entry reads
 * back as last written.
 */

/*
 * Control word 5, bits 0 and 2, is the X server's crosshair: the model's
 * approximation is a one-pixel line across the raster each way through the
 * position, in colour word 1. Word 4, bit 2 alone, draws nothing.
 */

/*
 * The cursor is drawn over a shown overlay pixel too, and where it is
 * transparent the overlay still shows.
 */

/* Reset clears every entry, so the cursor is off. */

/*
 * Values with no known meaning are reported once each: glyph value 15,
 * plane values 1 and 2, the second display channel (bit 5, which draws
 * nothing), the crosshair, control bits outside 0-5 and 31:30, and an
 * entry no software writes. Glyph 15 and planes 1 and 2 draw nothing.
 */

/* The cursor's entries migrate, and the destination draws it. */

/* x-dma-stats: a JSON string in the reply, parsed. */
static QDict *odsy_dma_stats(QTestState *qts)
{
    QDict *resp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                            "{'path': %s, 'property': 'x-dma-stats'}}", BOARD);
    QDict *stats = qobject_to(QDict, qobject_from_json(
        qdict_get_str(resp, "return"), &error_abort));

    qobject_unref(resp);
    return stats;
}

/* The cell of x-dma-stats for a destination and source bytes a pixel. */
static int64_t odsy_dma_cell(QDict *stats, const char *kind, int bytes,
                             const char *field)
{
    QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(stats, "cells"), e) {
        QDict *c = qobject_to(QDict, qlist_entry_obj(e));

        if (g_str_equal(qdict_get_str(c, "kind"), kind) &&
            qdict_get_int(c, "bytes") == bytes) {
            return qdict_get_int(c, field);
        }
    }
    return 0;
}

/* One 0xe01 descriptor of w by h pixels of bpp bytes, onto the screen. */
static void dma_screen(QTestState *qts, uint32_t x, uint32_t y, uint32_t w,
                       uint32_t h, uint32_t bpp, uint32_t control)
{
    const uint64_t table = 0xb80000, source = 0xb84000;
    uint8_t pixels[64] = { 0 }, tbl[ODSY_DMA_TABLE_HEADER + 2 * 8] = { 0 };

    g_assert_cmpuint(w * h * bpp, <=, sizeof(pixels));
    stl_be_p(&tbl[0x00], 0x100);
    stl_be_p(&tbl[0x04], y << 16 | x);
    stl_be_p(&tbl[0x08], 2);
    stl_be_p(&tbl[0x0c], h << 16 | w);
    stl_be_p(&tbl[0x10], 0x8263305a);
    stl_be_p(&tbl[0x18], w * bpp);
    stl_be_p(&tbl[ODSY_DMA_HDR_CONTROL], control);
    stq_be_p(&tbl[ODSY_DMA_TABLE_HEADER],
             ODSY_DMA_PTE(source, w * h * bpp));
    qtest_memwrite(qts, table, tbl, sizeof(tbl));
    qtest_memwrite(qts, source, pixels, sizeof(pixels));
    dma_descriptor(qts, ODSY_CMD_DMA_IMAGE, table);
}

/*
 * x-dma-stats tells the row-store path from the per-pixel one. A 4-byte
 * RGBA image onto the screen goes by rows; 3-byte pixels go one at a time,
 * and the counters name that reason.
 */
static void test_dma_stats_split_row_and_pixel_paths(void)
{
    QTestState *qts = board_start("");
    QDict *stats;

    qtest_writeq(qts, BEDROCK_NODE0 + BEDROCK_MD_MEMORY_CONFIG,
                 BEDROCK_MD_INSTALLED_BANKS);
    /* The scan-out's frame buffer at 0x100 (PB&J entry 0x2801). */
    qtest_writeq(qts, WIDGET + ODSY_BACKEND_SELECT,
                 (uint64_t)ODSY_BACKEND_HDR(0x2801, 1) << 32 | 0x100);
    /* Select it, two tiles a row, as the draw target. */
    user_cmd_push(qts, ODSY_CMD_DEST_SELECT);
    user_cmd_push(qts, 0x100);
    user_cmd_push(qts, 2);
    user_cmd_push(qts, 0x00406d50);
    user_cmd_push(qts, 0);

    stats = odsy_dma_stats(qts);
    g_assert_cmpint(qdict_get_int(stats, "seen"), ==, 0);
    qobject_unref(stats);

    dma_screen(qts, 5, 3, 3, 2, 4, 0x32010000);
    dma_screen(qts, 5, 6, 4, 1, 3, 0x32070000);
    stats = odsy_dma_stats(qts);
    g_assert_cmpint(qdict_get_int(stats, "seen"), ==, 2);
    g_assert_cmpint(qdict_get_int(stats, "declined"), ==, 0);
    g_assert_cmpint(odsy_dma_cell(stats, "screen", 4, "descriptors"), ==, 1);
    g_assert_cmpint(odsy_dma_cell(stats, "screen", 4, "pixels"), ==, 6);
    g_assert_cmpint(odsy_dma_cell(stats, "screen", 3, "descriptors"), ==, 1);
    g_assert_cmpint(odsy_dma_cell(stats, "screen", 3, "pixels"), ==, 4);
    g_assert_cmpint(odsy_dma_cell(stats, "screen", 3, "fast_pixels"), ==, 0);
    g_assert_cmpint(qdict_get_int(qdict_get_qdict(stats, "slow"), "size"),
                    ==, 1);
    if (!g_getenv("ODSY_TEST_GPU")) {
        /* The GPU unit draws by its own path, so it takes no row stores. */
        g_assert_cmpint(odsy_dma_cell(stats, "screen", 4, "fast_pixels"),
                        ==, 6);
        g_assert_cmpint(odsy_dma_cell(stats, "screen", 4, "fast_descriptors"),
                        ==, 1);
    }
    qobject_unref(stats);
    board_quit(qts);
}

/*
 * Meson runs this binary once per group in sn1-odyssey-test-groups.txt,
 * naming the group's GLib paths with --group-path, so that its groups run
 * at once. Only the cases a group takes are registered. GLib's own -p
 * selects as well, but it reports each path as a separate TAP plan, which
 * Meson rejects. A path names one case or a suite whose cases directly
 * under it all join the group. Without --group-path, every case runs.
 */
static GPtrArray *group_paths;

static void take_group_paths(int *argc, char **argv)
{
    int kept = 1;

    for (int i = 1; i < *argc; i++) {
        if (g_str_equal(argv[i], "--group-path") && i + 1 < *argc) {
            if (!group_paths) {
                group_paths = g_ptr_array_new();
            }
            g_ptr_array_add(group_paths, argv[++i]);
        } else {
            argv[kept++] = argv[i];
        }
    }
    argv[kept] = NULL;
    *argc = kept;
}

static bool in_group(const char *path)
{
    g_autofree char *full = g_strdup_printf("/%s/%s", qtest_get_arch(),
                                            path);
    g_autofree char *suite = g_path_get_dirname(full);

    if (!group_paths) {
        return true;
    }
    for (guint i = 0; i < group_paths->len; i++) {
        const char *taken = g_ptr_array_index(group_paths, i);

        if (g_str_equal(taken, full) || g_str_equal(taken, suite)) {
            return true;
        }
    }
    return false;
}

static void add_case(const char *path, GTestFunc fn)
{
    if (in_group(path)) {
        qtest_add_data_func(path, fn, shared_case_run);
    }
}

static void add_fresh_case(const char *path, GTestFunc fn)
{
    if (in_group(path)) {
        qtest_add_func(path, fn);
    }
}


/* Position-weighted sum of a frame's pixels, which a shifted row changes. */

/* Draw to a checked picture of the unchanged screen, as a viewer sees it. */

/*
 * x-gpu scan-out: a viewer lent the GPU-composed frame sees what the CPU
 * resolves (drawables, index fill, cursor). Needs an adapter that exports
 * its frames: dma-bufs, NT handles or IOSurfaces (VULKAN_EXPORT).
 */

int main(int argc, char **argv)
{
    int result;

    take_group_paths(&argc, argv);
    g_test_init(&argc, &argv, NULL);
    if (g_getenv("ODSY_TEST_GPU")) {
        qtest_gpu_software_default();
    }
    prom_path = create_prom();
    add_case("sn1/odyssey/identity-carries-part-and-revision",
             test_identity_carries_part_and_revision);
    add_case("sn1/odyssey/configuration-block-mirrors-both-halves",
             test_configuration_block_mirrors_both_halves);
    add_case("sn1/odyssey/widget-control-reads-back",
             test_widget_control_reads_back);
    add_case("sn1/odyssey/memory-configuration-follows-properties",
             test_memory_configuration_follows_properties);
    add_fresh_case("sn1/odyssey/profile-selects-identity-and-memory",
             test_profile_selects_identity_and_memory);
    add_fresh_case("sn1/odyssey/v12-profile-memory-word-bits",
             test_v12_profile_memory_word_bits);
    add_case("sn1/odyssey/board-identity-part-answers",
             test_board_identity_part_answers);
    add_fresh_case("sn1/odyssey/profile-names-its-board",
             test_profile_names_its_board);
    add_fresh_case("sn1/odyssey/interrupt-registers",
             test_interrupt_registers);
    add_fresh_case("sn1/odyssey/interrupt-enable-set-and-clear",
             test_interrupt_enable_set_and_clear);
    add_case("sn1/odyssey/interrupt-clear-acknowledges-flags",
             test_interrupt_clear_acknowledges_flags);
    add_case("sn1/odyssey/interrupt-flags-take-written-value",
             test_interrupt_flags_take_written_value);
    add_case("sn1/odyssey/lowater-not-raised-while-disabled",
             test_lowater_not_raised_while_disabled);
    add_case("sn1/odyssey/board-status-reports-fifo-ready",
             test_board_status_reports_fifo_ready);
    add_fresh_case("sn1/odyssey/reset-clears-flag-level",
             test_reset_clears_flag_level);
    add_case("sn1/odyssey/command-fifo-lowater-interrupt",
             test_command_fifo_lowater_interrupt);
    add_fresh_case("sn1/odyssey/interrupt-packet-composition",
             test_interrupt_packet_composition);
    add_case("sn1/odyssey/flag-interrupt-uses-routed-vector",
             test_flag_interrupt_uses_routed_vector);
    add_case("sn1/odyssey/interrupt-packet-reaches-bedrock-pending",
             test_interrupt_packet_reaches_bedrock_pending);
    add_case("sn1/odyssey/baseio-prom-diagnostic-registers",
             test_baseio_prom_diagnostic_registers);
    add_fresh_case("sn1/odyssey/command-fifo-sequencer-registers",
             test_command_fifo_sequencer_registers);
    add_case("sn1/odyssey/command-fifo-selftest",
             test_command_fifo_selftest);
    add_case("sn1/odyssey/reset-restores-documented-values",
             test_reset_restores_the_documented_values);
    add_case("sn1/odyssey/i2c-opt-port-pll-register-write",
             test_i2c_opt_port_pll_register_write);
    add_case("sn1/odyssey/i2c-opt-port-ddc-register-read",
             test_i2c_opt_port_ddc_register_read);
    add_case("sn1/odyssey/i2c-reset-state-poll-terminates",
             test_i2c_reset_state_poll_terminates);
    add_fresh_case("sn1/odyssey/dm5-option-port-reaches-the-breakout-box",
                   test_dm5_option_port_reaches_the_breakout_box);
    add_fresh_case("sn1/odyssey/dm5-read-from-the-box-returns-no-data",
                   test_dm5_read_from_the_box_returns_no_data);
    add_fresh_case("sn1/odyssey/dm5-needs-a-v12", test_dm5_needs_a_v12);
    add_case("sn1/odyssey/compositor-address-bytes-are-refused",
             test_compositor_address_bytes_are_refused);
    add_case("sn1/odyssey/reset-mid-primitive-does-not-hang",
             test_reset_mid_primitive_does_not_hang);
    add_case("sn1/odyssey/command-fifo-copyrect-large-offscreen",
             test_command_fifo_copyrect_large_offscreen);
    add_fresh_case("sn1/odyssey/command-fifo-host-write-sync",
             test_command_fifo_host_write_sync);
    add_fresh_case("sn1/odyssey/processor-credit-return",
             test_processor_credit_return);
    add_fresh_case("sn1/odyssey/dma-stats-split-row-and-pixel-paths",
             test_dma_stats_split_row_and_pixel_paths);
    result = g_test_run();
    if (shared_board) {
        qtest_quit(shared_board);
    }
    g_assert_cmpint(g_unlink(prom_path), ==, 0);
    return result;
}

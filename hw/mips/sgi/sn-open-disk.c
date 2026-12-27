/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Shared SGI Volume Header, EFS, XFS, and ELF64 disk/CD kernel loader for
 * open-source SN0 (IP27) and SN1 (IP35) PROM boot.
 *
 * Scans attached SCSI disks and CD-ROMs for an SGI Volume Header (0x0be5a941),
 * locates an IRIX 64-bit ELF kernel from an XFS or EFS partition (or volume
 * directory), and loads it into Node 0 RAM without requiring -kernel or a
 * copyrighted SGI PROM image.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/error-report.h"
#include "hw/core/boards.h"
#include "hw/scsi/scsi.h"
#include "system/block-backend.h"
#include "elf.h"
#include "sn-open-disk.h"

#define SGI_VH_MAGIC        0x0be5a941U
#define SGI_VH_VD_COUNT     15
#define SGI_VH_PT_COUNT     16

#define EFS_MAGIC           0x00072959U
#define EFS_NEWMAGIC        0x0007295aU
#define EFS_DIRBLK_MAGIC    0xbeefU
#define EFS_ROOT_INO        2U

#define XFS_SB_MAGIC        0x58465342U /* "XFSB" */
#define XFS_INO_MAGIC       0x494eU     /* "IN" */
#define XFS_DIR2_BLOCK_MAG  0x58443242U /* "XD2B" */
#define XFS_DIR2_DATA_MAG   0x58443244U /* "XD2D" */
#define XFS_DIR2_BLOCK3_MAG 0x58444233U /* "XDB3" */
#define XFS_DIR2_DATA3_MAG  0x58444433U /* "XDD3" */

#define MAX_KERNEL_BYTES      (32U * 1024U * 1024U)
#define SN_OPEN_MAX_SCSI_DEVS 16

typedef struct SgiVhPart {
    uint32_t nblocks;
    uint32_t firstlbn;
    uint32_t ptype;
} SgiVhPart;

typedef struct SgiVhVd {
    char name[9];
    uint32_t lbn;
    uint32_t nbytes;
} SgiVhVd;

typedef struct SgiVh {
    SgiVhVd vd[SGI_VH_VD_COUNT];
    SgiVhPart pt[SGI_VH_PT_COUNT];
} SgiVh;

typedef struct ScsiCandidate {
    BlockBackend *blk;
    uint64_t size;
    unsigned int bus_idx;
    unsigned int scsi_id;
    bool is_cd;
    bool has_vh;
    SgiVh vh;
} ScsiCandidate;

typedef struct ScsiCollectCtx {
    ScsiCandidate devs[SN_OPEN_MAX_SCSI_DEVS];
    unsigned int count;
} ScsiCollectCtx;

uint64_t sgi_sn_open_load_elf64_buf(uint8_t *ram0, uint64_t ram0_size,
                                    const uint8_t *data, size_t len,
                                    const char *label)
{
    if (!data || len < sizeof(Elf64_Ehdr) ||
        memcmp(data, ELFMAG, SELFMAG) != 0 ||
        data[EI_CLASS] != ELFCLASS64) {
        error_report("sn-open-prom: %s is not a valid ELF64 kernel", label);
        exit(1);
    }

    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)data;
    uint64_t entry = be64_to_cpu(eh->e_entry);
    uint64_t phoff = be64_to_cpu(eh->e_phoff);
    uint16_t phentsize = be16_to_cpu(eh->e_phentsize);
    uint16_t phnum = be16_to_cpu(eh->e_phnum);

    for (uint16_t i = 0; i < phnum; i++) {
        if (phoff + (uint64_t)(i + 1) * phentsize > len) {
            break;
        }
        const Elf64_Phdr *ph =
            (const Elf64_Phdr *)(data + phoff + (uint64_t)i * phentsize);
        if (be32_to_cpu(ph->p_type) != PT_LOAD) {
            continue;
        }
        uint64_t offset = be64_to_cpu(ph->p_offset);
        uint64_t vaddr = be64_to_cpu(ph->p_vaddr);
        uint64_t filesz = be64_to_cpu(ph->p_filesz);
        uint64_t memsz = be64_to_cpu(ph->p_memsz);
        uint64_t paddr = vaddr & 0x00ffffffULL;
        if (paddr + memsz > ram0_size) {
            error_report("sn-open-prom: %s segment 0x%" PRIx64
                         " exceeds Node 0 RAM", label, paddr);
            exit(1);
        }
        if (filesz > 0 && offset + filesz <= len) {
            memcpy(ram0 + paddr, data + offset, filesz);
        }
        if (memsz > filesz) {
            memset(ram0 + paddr + filesz, 0, memsz - filesz);
        }
    }
    return entry;
}

uint64_t sgi_sn_open_load_elf64_file(uint8_t *ram0, uint64_t ram0_size,
                                     const char *filename)
{
    gsize len = 0;
    g_autofree char *data = NULL;
    if (!g_file_get_contents(filename, &data, &len, NULL) || len < 64) {
        error_report("sn-open-prom: failed to read kernel %s", filename);
        exit(1);
    }
    return sgi_sn_open_load_elf64_buf(ram0, ram0_size,
                                      (const uint8_t *)data, len, filename);
}

static bool blk_read_exact(BlockBackend *blk, uint64_t off,
                           void *buf, size_t len)
{
    if (len == 0) {
        return true;
    }
    return blk_pread(blk, (int64_t)off, (int64_t)len, buf, 0) >= 0;
}

static bool parse_sgi_vh(BlockBackend *blk, SgiVh *vh)
{
    uint8_t sec[512];
    if (!blk_read_exact(blk, 0, sec, sizeof(sec))) {
        return false;
    }
    if (ldl_be_p(sec) != SGI_VH_MAGIC) {
        return false;
    }
    memset(vh, 0, sizeof(*vh));
    for (unsigned int i = 0; i < SGI_VH_VD_COUNT; i++) {
        const uint8_t *p = sec + 72 + i * 16;
        memcpy(vh->vd[i].name, p, 8);
        vh->vd[i].name[8] = '\0';
        vh->vd[i].lbn = ldl_be_p(p + 8);
        vh->vd[i].nbytes = ldl_be_p(p + 12);
    }
    for (unsigned int i = 0; i < SGI_VH_PT_COUNT; i++) {
        const uint8_t *p = sec + 312 + i * 12;
        vh->pt[i].nblocks = ldl_be_p(p + 0);
        vh->pt[i].firstlbn = ldl_be_p(p + 4);
        vh->pt[i].ptype = ldl_be_p(p + 8);
    }
    return true;
}

/* ---- Read-only SGI EFS parser ---- */

typedef struct EfsFs {
    BlockBackend *blk;
    uint64_t part_off;
    uint32_t firstcg;
    uint32_t cgfsize;
    uint16_t cgisize;
} EfsFs;

typedef struct EfsExt {
    uint32_t bn;
    uint8_t len;
    uint32_t off;
} EfsExt;

static bool efs_mount(BlockBackend *blk, uint64_t part_off, EfsFs *fs)
{
    uint8_t sb[512];
    if (!blk_read_exact(blk, part_off + 512, sb, sizeof(sb))) {
        return false;
    }
    uint32_t magic = ldl_be_p(sb + 26);
    /* fs_magic is at offset 26 (packed) or 28 depending on alignment */
    if (magic != EFS_MAGIC && magic != EFS_NEWMAGIC) {
        magic = ldl_be_p(sb + 28);
        if (magic != EFS_MAGIC && magic != EFS_NEWMAGIC) {
            return false;
        }
    }
    fs->blk = blk;
    fs->part_off = part_off;
    fs->firstcg = ldl_be_p(sb + 4);
    fs->cgfsize = ldl_be_p(sb + 8);
    fs->cgisize = lduw_be_p(sb + 12);
    return fs->cgisize > 0 && fs->cgfsize > 0;
}

static uint8_t *efs_read_inode_data(const EfsFs *fs, uint32_t ino,
                                    size_t *out_size)
{
    uint32_t ipc = (uint32_t)fs->cgisize * 4U;
    uint32_t cg = ino / ipc;
    uint32_t idx = ino % ipc;
    uint64_t blk = (uint64_t)fs->firstcg + (uint64_t)cg * fs->cgfsize +
                   (idx / 4U);
    uint8_t sec[512];

    if (!blk_read_exact(fs->blk, fs->part_off + blk * 512ULL, sec, 512)) {
        return NULL;
    }
    const uint8_t *raw = sec + (idx % 4U) * 128U;
    uint32_t size = ldl_be_p(raw + 8);
    uint16_t numextents = lduw_be_p(raw + 28);
    if (size == 0 || size > MAX_KERNEL_BYTES || numextents == 0) {
        return NULL;
    }

    EfsExt direct[12];
    unsigned int dcnt = MIN(numextents, 12U);
    for (unsigned int i = 0; i < dcnt; i++) {
        uint32_t w0 = ldl_be_p(raw + 32 + i * 8);
        uint32_t w1 = ldl_be_p(raw + 36 + i * 8);
        direct[i].bn = w0 & 0xffffffU;
        direct[i].len = (uint8_t)((w1 >> 24) & 0xffU);
        direct[i].off = w1 & 0xffffffU;
    }

    g_autofree EfsExt *all_exts = NULL;
    const EfsExt *exts = direct;
    unsigned int ext_count = dcnt;

    if (numextents > 12) {
        unsigned int num_ind = direct[0].off;
        if (num_ind == 0 || num_ind > 12) {
            return NULL;
        }
        all_exts = g_new0(EfsExt, numextents);
        ext_count = 0;
        for (unsigned int i = 0; i < num_ind && ext_count < numextents; i++) {
            size_t ind_bytes = (size_t)direct[i].len * 512U;
            g_autofree uint8_t *ibuf = g_malloc(ind_bytes);
            if (!blk_read_exact(fs->blk,
                                fs->part_off + (uint64_t)direct[i].bn * 512ULL,
                                ibuf, ind_bytes)) {
                return NULL;
            }
            for (size_t j = 0; j + 8 <= ind_bytes && ext_count < numextents;
                 j += 8) {
                uint32_t w0 = ldl_be_p(ibuf + j);
                uint32_t w1 = ldl_be_p(ibuf + j + 4);
                all_exts[ext_count].bn = w0 & 0xffffffU;
                all_exts[ext_count].len = (uint8_t)((w1 >> 24) & 0xffU);
                all_exts[ext_count].off = w1 & 0xffffffU;
                ext_count++;
            }
        }
        exts = all_exts;
    }

    uint8_t *out = g_malloc(size);
    size_t pos = 0;
    for (unsigned int i = 0; i < ext_count && pos < size; i++) {
        size_t chunk = (size_t)exts[i].len * 512U;
        size_t take = MIN(chunk, size - pos);
        if (!blk_read_exact(fs->blk,
                            fs->part_off + (uint64_t)exts[i].bn * 512ULL,
                            out + pos, take)) {
            g_free(out);
            return NULL;
        }
        pos += take;
    }
    *out_size = size;
    return out;
}

static uint32_t efs_dir_lookup(const EfsFs *fs, uint32_t dir_ino,
                               const char *name)
{
    size_t dsize = 0;
    g_autofree uint8_t *data = efs_read_inode_data(fs, dir_ino, &dsize);
    if (!data) {
        return 0;
    }
    size_t nlen = strlen(name);
    for (size_t off = 0; off + 512 <= dsize; off += 512) {
        const uint8_t *blk = data + off;
        if (lduw_be_p(blk) != EFS_DIRBLK_MAGIC) {
            continue;
        }
        uint8_t slots = blk[3];
        for (unsigned int s = 0; s < slots && 4 + s < 512; s++) {
            unsigned int so = (unsigned int)blk[4 + s] * 2U;
            if (so == 0 || so + 5 >= 512) {
                continue;
            }
            uint8_t elen = blk[so + 4];
            if (so + 5 + elen <= 512 && elen == nlen &&
                memcmp(blk + so + 5, name, nlen) == 0) {
                return ldl_be_p(blk + so);
            }
        }
    }
    return 0;
}

static uint8_t *efs_read_path(const EfsFs *fs, const char *path,
                              size_t *out_size)
{
    g_auto(GStrv) parts = g_strsplit(path, "/", 0);
    uint32_t ino = EFS_ROOT_INO;

    for (size_t i = 0; parts[i]; i++) {
        if (!*parts[i]) {
            continue;
        }
        ino = efs_dir_lookup(fs, ino, parts[i]);
        if (ino == 0) {
            return NULL;
        }
    }
    return efs_read_inode_data(fs, ino, out_size);
}

/* ---- Read-only SGI XFS v1/v2 parser ---- */

typedef struct XfsFs {
    BlockBackend *blk;
    uint64_t part_off;
    uint32_t bsize;
    uint64_t rootino;
    uint32_t agblocks;
    uint16_t inodesize;
    uint8_t inopblog;
    uint8_t agblklog;
    uint8_t dirblklog;
    bool dir_v2;
} XfsFs;

static bool xfs_mount(BlockBackend *blk, uint64_t part_off, XfsFs *fs)
{
    uint8_t sb[512];
    if (!blk_read_exact(blk, part_off, sb, sizeof(sb))) {
        return false;
    }
    if (ldl_be_p(sb) != XFS_SB_MAGIC) {
        return false;
    }
    fs->blk = blk;
    fs->part_off = part_off;
    fs->bsize = ldl_be_p(sb + 4);
    fs->rootino = ldq_be_p(sb + 56);
    fs->agblocks = ldl_be_p(sb + 84);
    fs->inodesize = lduw_be_p(sb + 104);
    fs->inopblog = sb[123];
    fs->agblklog = sb[124];
    uint16_t ver = lduw_be_p(sb + 100);
    fs->dir_v2 = (ver & 0x000fU) >= 4U && (ver & 0x0040U);
    fs->dirblklog = fs->dir_v2 ? sb[192] : 0;
    return fs->bsize >= 512 && fs->inodesize >= 256 && fs->agblocks > 0;
}

static uint64_t xfs_ino_offset(const XfsFs *fs, uint64_t ino)
{
    uint64_t ag = ino >> (fs->agblklog + fs->inopblog);
    uint64_t agblk = (ino >> fs->inopblog) & ((1ULL << fs->agblklog) - 1ULL);
    uint64_t idx = ino & ((1ULL << fs->inopblog) - 1ULL);
    return fs->part_off + (ag * fs->agblocks + agblk) * fs->bsize +
           idx * fs->inodesize;
}

static uint64_t xfs_fsb_offset(const XfsFs *fs, uint64_t fsb)
{
    uint64_t ag = fsb >> fs->agblklog;
    uint64_t blk = fsb & ((1ULL << fs->agblklog) - 1ULL);
    return fs->part_off + (ag * fs->agblocks + blk) * fs->bsize;
}

typedef struct XfsExt {
    uint64_t startoff;
    uint64_t startblk;
    uint32_t blkcnt;
} XfsExt;

static void xfs_unpack_ext(const uint8_t *p, XfsExt *e)
{
    uint64_t hi = ldq_be_p(p);
    uint64_t lo = ldq_be_p(p + 8);
    e->startoff = (hi >> 9) & ((1ULL << 54) - 1ULL);
    e->startblk = ((hi & 0x1ffULL) << 43) | (lo >> 21);
    e->blkcnt = (uint32_t)(lo & ((1ULL << 21) - 1ULL));
}

static bool xfs_read_btree_extents(const XfsFs *fs, const uint8_t *node,
                                   size_t node_len, bool is_root,
                                   GArray *exts, int depth)
{
    if (depth > 8 || node_len < 16) {
        return false;
    }
    uint16_t level, numrecs;
    size_t hdr_size;
    if (is_root) {
        level = lduw_be_p(node + 0);
        numrecs = lduw_be_p(node + 2);
        hdr_size = 4;
    } else {
        uint32_t mag = ldl_be_p(node + 0);
        bool v3 = (mag == 0x424d4133U); /* "BMA3" */
        if (mag != 0x424d4150U && !v3) { /* "BMAP" */
            return false;
        }
        level = lduw_be_p(node + 4);
        numrecs = lduw_be_p(node + 6);
        hdr_size = v3 ? 72 : 24;
    }

    if (level == 0) {
        for (uint16_t i = 0; i < numrecs; i++) {
            size_t off = hdr_size + (size_t)i * 16U;
            if (off + 16 > node_len) {
                break;
            }
            XfsExt e;
            xfs_unpack_ext(node + off, &e);
            g_array_append_val(exts, e);
        }
        return true;
    }

    /* Internal node: 8-byte keys followed by 8-byte child pointers */
    size_t maxrecs = (node_len - hdr_size) / 16U;
    size_t ptr_base = hdr_size + maxrecs * 8U;
    g_autofree uint8_t *child = g_malloc(fs->bsize);

    for (uint16_t i = 0; i < numrecs; i++) {
        size_t poff = ptr_base + (size_t)i * 8U;
        if (poff + 8 > node_len) {
            break;
        }
        uint64_t fsb = ldq_be_p(node + poff);
        if (!blk_read_exact(fs->blk, xfs_fsb_offset(fs, fsb),
                            child, fs->bsize)) {
            return false;
        }
        if (!xfs_read_btree_extents(fs, child, fs->bsize, false,
                                    exts, depth + 1)) {
            return false;
        }
    }
    return true;
}

static uint8_t *xfs_read_inode_data(const XfsFs *fs, uint64_t ino,
                                    size_t *out_size)
{
    g_autofree uint8_t *ibuf = g_malloc(fs->inodesize);
    if (!blk_read_exact(fs->blk, xfs_ino_offset(fs, ino),
                        ibuf, fs->inodesize)) {
        return NULL;
    }
    if (lduw_be_p(ibuf) != XFS_INO_MAGIC) {
        return NULL;
    }
    uint8_t ver = ibuf[4];
    uint8_t fmt = ibuf[5];
    uint64_t size = ldq_be_p(ibuf + 56);
    uint32_t nextents = ldl_be_p(ibuf + 76);
    size_t fork_off = (ver >= 3) ? 176U : 100U;
    size_t fork_len = fs->inodesize - fork_off;
    if (size == 0 || size > MAX_KERNEL_BYTES || fork_off >= fs->inodesize) {
        return NULL;
    }

    g_autoptr(GArray) exts = g_array_new(FALSE, FALSE, sizeof(XfsExt));
    if (fmt == 2) { /* XFS_DINODE_FMT_EXTENTS */
        for (uint32_t i = 0; i < nextents && (size_t)(i + 1) * 16 <= fork_len;
             i++) {
            XfsExt e;
            xfs_unpack_ext(ibuf + fork_off + (size_t)i * 16U, &e);
            g_array_append_val(exts, e);
        }
    } else if (fmt == 3) { /* XFS_DINODE_FMT_BTREE */
        if (!xfs_read_btree_extents(fs, ibuf + fork_off, fork_len,
                                    true, exts, 0)) {
            return NULL;
        }
    } else {
        return NULL;
    }

    uint8_t *out = g_malloc0(size);
    for (guint i = 0; i < exts->len; i++) {
        XfsExt *e = &g_array_index(exts, XfsExt, i);
        uint64_t foff = e->startoff * fs->bsize;
        if (foff >= size) {
            continue;
        }
        size_t take = MIN((uint64_t)e->blkcnt * fs->bsize, size - foff);
        if (!blk_read_exact(fs->blk, xfs_fsb_offset(fs, e->startblk),
                            out + foff, take)) {
            g_free(out);
            return NULL;
        }
    }
    *out_size = size;
    return out;
}

static uint64_t xfs_dir_lookup(const XfsFs *fs, uint64_t dir_ino,
                               const char *name)
{
    g_autofree uint8_t *ibuf = g_malloc(fs->inodesize);
    if (!blk_read_exact(fs->blk, xfs_ino_offset(fs, dir_ino),
                        ibuf, fs->inodesize)) {
        return 0;
    }
    if (lduw_be_p(ibuf) != XFS_INO_MAGIC) {
        return 0;
    }
    uint8_t ver = ibuf[4];
    uint8_t fmt = ibuf[5];
    size_t fork_off = (ver >= 3) ? 176U : 100U;
    size_t fork_len = fs->inodesize - fork_off;
    size_t nlen = strlen(name);

    if (fmt == 1) { /* Shortform directory */
        const uint8_t *d = ibuf + fork_off;
        if (!fs->dir_v2) {
            /* XFS v1 shortform: parent(4), count(1) or count(1), pad(1), par */
            uint8_t cnt = d[0];
            size_t p = 6;
            for (unsigned int i = 0; i < cnt && p + 7 <= fork_len; i++) {
                uint8_t elen = d[p];
                if (p + 3 + elen + 4 > fork_len) {
                    break;
                }
                if (elen == nlen && memcmp(d + p + 3, name, nlen) == 0) {
                    return ldl_be_p(d + p + 3 + elen);
                }
                p += 3 + elen + 4;
            }
        } else {
            uint8_t cnt = d[0];
            uint8_t i8cnt = d[1];
            size_t ino_sz = i8cnt ? 8U : 4U;
            size_t p = 2 + ino_sz;
            for (unsigned int i = 0; i < cnt && p + 3 + ino_sz <= fork_len;
                 i++) {
                uint8_t elen = d[p];
                if (p + 3 + elen + ino_sz > fork_len) {
                    break;
                }
                if (elen == nlen && memcmp(d + p + 3, name, nlen) == 0) {
                    return i8cnt ? ldq_be_p(d + p + 3 + elen)
                                 : (uint64_t)ldl_be_p(d + p + 3 + elen);
                }
                p += 3 + elen + ino_sz;
            }
        }
        return 0;
    }

    /* Block/Leaf directory (XFS v2 or v1) */
    size_t dsize = 0;
    g_autofree uint8_t *data = xfs_read_inode_data(fs, dir_ino, &dsize);
    if (!data) {
        return 0;
    }
    size_t dblk_sz = (size_t)fs->bsize << fs->dirblklog;
    for (size_t boff = 0; boff + dblk_sz <= dsize; boff += dblk_sz) {
        const uint8_t *blk = data + boff;
        uint32_t mag = ldl_be_p(blk);
        if (mag == XFS_DIR2_BLOCK_MAG || mag == XFS_DIR2_DATA_MAG ||
            mag == XFS_DIR2_BLOCK3_MAG || mag == XFS_DIR2_DATA3_MAG) {
            size_t p = (mag == XFS_DIR2_BLOCK3_MAG ||
                        mag == XFS_DIR2_DATA3_MAG) ? 64U : 16U;
            while (p + 12 <= dblk_sz) {
                uint16_t freetag = lduw_be_p(blk + p);
                if (freetag == 0xffffU) {
                    uint16_t flen = lduw_be_p(blk + p + 2);
                    if (flen == 0) {
                        break;
                    }
                    p += flen;
                    continue;
                }
                uint64_t eino = ldq_be_p(blk + p);
                uint8_t elen = blk[p + 8];
                if (eino == 0 || elen == 0 || p + 9 + elen + 2 > dblk_sz) {
                    break;
                }
                if (elen == nlen && memcmp(blk + p + 9, name, nlen) == 0) {
                    return eino;
                }
                size_t entsz = (9 + elen + 2 + 7) & ~7U;
                p += entsz;
            }
        }
    }
    return 0;
}

static uint8_t *xfs_read_path(const XfsFs *fs, const char *path,
                              size_t *out_size)
{
    g_auto(GStrv) parts = g_strsplit(path, "/", 0);
    uint64_t ino = fs->rootino;

    for (size_t i = 0; parts[i]; i++) {
        if (!*parts[i]) {
            continue;
        }
        ino = xfs_dir_lookup(fs, ino, parts[i]);
        if (ino == 0) {
            return NULL;
        }
    }
    return xfs_read_inode_data(fs, ino, out_size);
}

/* ---- SCSI device discovery and kernel boot ---- */

static int collect_scsi_cb(Object *obj, void *opaque)
{
    ScsiCollectCtx *ctx = opaque;
    if (ctx->count >= SN_OPEN_MAX_SCSI_DEVS ||
        !object_dynamic_cast(obj, TYPE_SCSI_DEVICE)) {
        return 0;
    }
    SCSIDevice *dev = SCSI_DEVICE(obj);
    BlockBackend *blk = dev->conf.blk;
    if (!blk || !blk_is_inserted(blk)) {
        return 0;
    }
    int64_t sz = blk_getlength(blk);
    if (sz <= 512) {
        return 0;
    }
    ScsiCandidate *c = &ctx->devs[ctx->count];
    c->blk = blk;
    c->size = (uint64_t)sz;
    c->scsi_id = dev->id;
    c->is_cd = object_dynamic_cast(obj, "scsi-cd") != NULL;
    c->bus_idx = 0;
    BusState *bus = qdev_get_parent_bus(DEVICE(dev));
    if (bus && bus->name && g_str_has_suffix(bus->name, ".1")) {
        c->bus_idx = 1;
    }
    c->has_vh = parse_sgi_vh(blk, &c->vh);
    ctx->count++;
    return 0;
}

static uint8_t *try_read_from_part(const ScsiCandidate *c, unsigned int pt_idx,
                                   const char *path, size_t *out_size)
{
    if (!c->has_vh || pt_idx >= SGI_VH_PT_COUNT ||
        c->vh.pt[pt_idx].nblocks == 0) {
        return NULL;
    }
    uint64_t poff = (uint64_t)c->vh.pt[pt_idx].firstlbn * 512ULL;
    XfsFs xfs;
    if (xfs_mount(c->blk, poff, &xfs)) {
        uint8_t *buf = xfs_read_path(&xfs, path, out_size);
        if (buf) {
            return buf;
        }
    }
    EfsFs efs;
    if (efs_mount(c->blk, poff, &efs)) {
        uint8_t *buf = efs_read_path(&efs, path, out_size);
        if (buf) {
            return buf;
        }
    }
    return NULL;
}

static uint8_t *try_read_from_vd(const ScsiCandidate *c, const char *name,
                                 size_t *out_size)
{
    if (!c->has_vh) {
        return NULL;
    }
    const char *base = strrchr(name, '/');
    base = base ? (base + 1) : name;
    for (unsigned int i = 0; i < SGI_VH_VD_COUNT; i++) {
        if (c->vh.vd[i].nbytes > 0 && c->vh.vd[i].nbytes <= MAX_KERNEL_BYTES &&
            strcmp(c->vh.vd[i].name, base) == 0) {
            uint8_t *buf = g_malloc(c->vh.vd[i].nbytes);
            if (blk_read_exact(c->blk, (uint64_t)c->vh.vd[i].lbn * 512ULL,
                               buf, c->vh.vd[i].nbytes)) {
                *out_size = c->vh.vd[i].nbytes;
                return buf;
            }
            g_free(buf);
        }
    }
    return NULL;
}

static void find_miniroot_hd(const ScsiCollectCtx *ctx, char *out_root,
                             size_t out_sz)
{
    for (unsigned int i = 0; i < ctx->count; i++) {
        const ScsiCandidate *c = &ctx->devs[i];
        if (!c->is_cd && c->has_vh && c->vh.pt[1].nblocks > 0) {
            snprintf(out_root, out_sz, "dks%ud%us1", c->bus_idx, c->scsi_id);
            return;
        }
    }
    snprintf(out_root, out_sz, "dks0d1s1");
}

bool sgi_sn_open_boot_disk(MachineState *machine,
                           uint8_t *ram0, uint64_t ram0_size,
                           const char *arch_kernel,
                           const char *explicit_path,
                           SNOpenDiskResult *out)
{
    ScsiCollectCtx ctx = { 0 };
    object_child_foreach_recursive(OBJECT(machine), collect_scsi_cb, &ctx);

    memset(out, 0, sizeof(*out));

    /* 1. If OSLoadFilename was explicitly specified, search all devices */
    if (explicit_path && *explicit_path) {
        static const unsigned int try_pts[] = { 0, 7, 1 };
        for (unsigned int i = 0; i < ctx.count; i++) {
            const ScsiCandidate *c = &ctx.devs[i];
            size_t ksize = 0;
            g_autofree uint8_t *kbuf = NULL;
            for (size_t p = 0; p < ARRAY_SIZE(try_pts) && !kbuf; p++) {
                kbuf = try_read_from_part(c, try_pts[p], explicit_path, &ksize);
                if (kbuf) {
                    snprintf(out->boot_path, sizeof(out->boot_path),
                             "dks%ud%us%u:%s", c->bus_idx, c->scsi_id,
                             try_pts[p], explicit_path);
                    if (try_pts[p] == 7) {
                        find_miniroot_hd(&ctx, out->root_dev,
                                         sizeof(out->root_dev));
                    } else {
                        snprintf(out->root_dev, sizeof(out->root_dev),
                                 "dks%ud%us%u", c->bus_idx, c->scsi_id,
                                 try_pts[p]);
                    }
                    out->entry = sgi_sn_open_load_elf64_buf(ram0, ram0_size,
                                                            kbuf, ksize,
                                                            out->boot_path);
                    return true;
                }
            }
            kbuf = try_read_from_vd(c, explicit_path, &ksize);
            if (kbuf) {
                snprintf(out->boot_path, sizeof(out->boot_path),
                         "dks%ud%u(vh):%s", c->bus_idx, c->scsi_id,
                         explicit_path);
                find_miniroot_hd(&ctx, out->root_dev, sizeof(out->root_dev));
                out->entry = sgi_sn_open_load_elf64_buf(ram0, ram0_size,
                                                        kbuf, ksize,
                                                        out->boot_path);
                return true;
            }
        }
        error_report("sn-open-prom: could not locate '%s' on any SCSI device",
                     explicit_path);
        return false;
    }

    /* 2. Prefer an installed IRIX root disk (/unix on scsi-hd partition 0) */
    for (unsigned int i = 0; i < ctx.count; i++) {
        const ScsiCandidate *c = &ctx.devs[i];
        if (c->is_cd) {
            continue;
        }
        size_t ksize = 0;
        g_autofree uint8_t *kbuf = try_read_from_part(c, 0, "/unix", &ksize);
        if (kbuf) {
            snprintf(out->boot_path, sizeof(out->boot_path),
                     "dks%ud%us0:/unix", c->bus_idx, c->scsi_id);
            snprintf(out->root_dev, sizeof(out->root_dev),
                     "dks%ud%us0", c->bus_idx, c->scsi_id);
            out->entry = sgi_sn_open_load_elf64_buf(ram0, ram0_size,
                                                    kbuf, ksize,
                                                    out->boot_path);
            return true;
        }
    }

    /* 3. Try IRIX installation CD (/dist/miniroot/<arch_kernel> on PT[7]) */
    g_autofree char *cd_path =
        g_strdup_printf("/dist/miniroot/%s", arch_kernel);
    for (unsigned int i = 0; i < ctx.count; i++) {
        const ScsiCandidate *c = &ctx.devs[i];
        size_t ksize = 0;
        g_autofree uint8_t *kbuf = try_read_from_part(c, 7, cd_path, &ksize);
        if (kbuf) {
            snprintf(out->boot_path, sizeof(out->boot_path),
                     "dks%ud%us7:%s", c->bus_idx, c->scsi_id, cd_path);
            find_miniroot_hd(&ctx, out->root_dev, sizeof(out->root_dev));
            out->entry = sgi_sn_open_load_elf64_buf(ram0, ram0_size,
                                                    kbuf, ksize,
                                                    out->boot_path);
            return true;
        }
    }

    /* 4. Fallback: check SGI volume header directory for arch_kernel / unix */
    for (unsigned int i = 0; i < ctx.count; i++) {
        const ScsiCandidate *c = &ctx.devs[i];
        size_t ksize = 0;
        g_autofree uint8_t *kbuf = try_read_from_vd(c, arch_kernel, &ksize);
        if (!kbuf) {
            kbuf = try_read_from_vd(c, "unix", &ksize);
        }
        if (kbuf) {
            snprintf(out->boot_path, sizeof(out->boot_path),
                     "dks%ud%u(vh):%s", c->bus_idx, c->scsi_id, arch_kernel);
            find_miniroot_hd(&ctx, out->root_dev, sizeof(out->root_dev));
            out->entry = sgi_sn_open_load_elf64_buf(ram0, ram0_size,
                                                    kbuf, ksize,
                                                    out->boot_path);
            return true;
        }
    }

    error_report("sn-open-prom: no bootable IRIX kernel found on SCSI "
                 "disks/CDs (tried /unix on partition 0 and %s on partition 7)",
                 cd_path);
    return false;
}

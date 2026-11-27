/* BIOS memory card file system (B0:32-36 open/lseek/read/write/close, B0:41-46 format/firstfile/nextfile/rename/
 * erase/undelete) on the card image of card.c. GT2 drove the card through raw sectors only; NFS3 uses the BIOS
 * files ("bu00:<name>"), all synchronous (open modes 1, 2, 0x200 | blocks << 16).
 *
 * Card layout (nocash psx-spx "Memory Card Data Format"): frame 0 header, frames 1-15 directory entries (one per
 * 8 KB block): +0 state (0x51 first block of a file, 0x52 middle, 0x53 last, 0xA0 free, 0xA1-0xA3 deleted),
 * +4 file size (first block), +8 next block (0-14, 0xFFFF = none), +0x0A name (up to 20 chars), +0x7F xor checksum.
 * Block n (1-15) is at byte n * 8192. */
#include <stdio.h>
#include <string.h>
#include "rt.h"
#include "card.h"
#include "savedata.h"

#define BLOCK 8192
#define NFD 16

typedef struct { int used, mode; int first; uint32_t pos, size; } Fcb;
static Fcb g_fcb[NFD];
static int g_log_fs = 64;

static uint8_t *dirf(int blk) { return card_image() + blk * 128; }

static void dir_checksum(uint8_t *f)
{
    uint8_t x = 0;
    for (int i = 0; i < 127; i++) x ^= f[i];
    f[127] = x;
}

/* "buXY:name" -> name, slot 1 only (X = 0); NULL for other devices */
static const char *card_name(const char *path)
{
    if (strncmp(path, "bu", 2) || path[2] != '0' || path[4] != ':') return 0;
    return path + 5;
}

static int find_file(const char *name)
{
    for (int b = 1; b < 16; b++) {
        uint8_t *f = dirf(b);
        if (f[0] == 0x51 && !strncmp((const char *)f + 0x0A, name, 20)) return b;
    }
    return 0;
}

static int next_block(int b)
{
    uint8_t *f = dirf(b);
    int n = f[8] | f[9] << 8;
    return n == 0xFFFF ? 0 : n + 1;
}

/* data block that holds byte `pos` of the file starting at `first` */
static int block_at(int first, uint32_t pos)
{
    int b = first;
    for (uint32_t i = 0; i < pos / BLOCK && b; i++) b = next_block(b);
    return b;
}

static void ram_str(uint32_t a, char *out, int n)
{
    int i = 0;
    for (; i < n - 1; i++) { out[i] = (char)mem_r8(a + i); if (!out[i]) break; }
    out[i] = 0;
}

static int fs_open(const char *path, uint32_t mode)
{
    const char *name = card_name(path);
    if (!name) return -1;
    int first = find_file(name);
    if (mode & 0x200) {                            /* create: blocks in the upper 16 bits; fails if it exists */
        int nblk = (int)(mode >> 16);
        if (first || nblk <= 0 || nblk > 15) return -1;
        int blks[15], k = 0;
        for (int b = 1; b < 16 && k < nblk; b++) if ((dirf(b)[0] & 0xF0) == 0xA0) blks[k++] = b;   /* free or deleted */
        if (k < nblk) return -1;
        for (int i = 0; i < nblk; i++) {
            uint8_t *f = dirf(blks[i]);
            memset(f, 0, 128);
            f[0] = i == 0 ? 0x51 : (i == nblk - 1 ? 0x53 : 0x52);
            if (nblk == 1) f[0] = 0x51;
            uint32_t size = i == 0 ? (uint32_t)nblk * BLOCK : 0;
            memcpy(f + 4, &size, 4);
            int nx = i + 1 < nblk ? blks[i + 1] - 1 : 0xFFFF;
            f[8] = (uint8_t)nx; f[9] = (uint8_t)(nx >> 8);
            if (i == 0) strncpy((char *)f + 0x0A, name, 20);
            dir_checksum(f);
            memset(card_image() + blks[i] * BLOCK, 0, BLOCK);
        }
        savedata_written();
        first = blks[0];
    }
    if (!first) return -1;
    for (int fd = 2; fd < NFD; fd++) {
        if (g_fcb[fd].used) continue;
        uint32_t size;
        memcpy(&size, dirf(first) + 4, 4);
        g_fcb[fd] = (Fcb){1, (int)mode, first, 0, size};
        return fd;
    }
    return -1;
}

static int32_t fs_rw(int fd, uint32_t buf, uint32_t len, int write)
{
    if (fd < 0 || fd >= NFD || !g_fcb[fd].used) return -1;
    Fcb *f = &g_fcb[fd];
    if (f->pos >= f->size) return 0;
    if (len > f->size - f->pos) len = f->size - f->pos;
    for (uint32_t i = 0; i < len; i++) {
        uint32_t p = f->pos + i;
        int b = block_at(f->first, p);
        if (!b) { len = i; break; }
        uint8_t *d = card_image() + b * BLOCK + p % BLOCK;
        if (write) *d = (uint8_t)mem_r8(buf + i); else mem_w8(buf + i, *d);
    }
    f->pos += len;
    if (write && len) savedata_written();
    return (int32_t)len;
}

/* BIOS direntry: name[20], attr, size, next (pointer), head (first block), system[4] */
static int g_find_next;            /* nextfile: directory entry to continue from */
static char g_find_pat[24];

static int wild_match(const char *pat, const char *s)
{
    for (; *pat; pat++, s++) {
        if (*pat == '*') return 1;
        if (!*s || (*pat != '?' && *pat != *s)) return 0;
    }
    return *s == 0;
}

static uint32_t find_from(int start, uint32_t de)
{
    for (int b = start; b < 16; b++) {
        uint8_t *f = dirf(b);
        if (f[0] != 0x51 || !wild_match(g_find_pat, (const char *)f + 0x0A)) continue;
        for (int i = 0; i < 20; i++) mem_w8(de + i, f[0x0A + i]);
        mem_w32(de + 20, 0x50);
        uint32_t size;
        memcpy(&size, f + 4, 4);
        mem_w32(de + 24, size);
        mem_w32(de + 28, 0);
        mem_w32(de + 32, (uint32_t)b);
        mem_w32(de + 36, 0);
        g_find_next = b + 1;
        return de;
    }
    g_find_next = 16;
    return 0;
}

static void free_chain(int first, uint8_t state_off)
{
    for (int b = first, guard = 0; b && guard < 15; guard++) {
        int nx = next_block(b);
        uint8_t *f = dirf(b);
        f[0] = (uint8_t)(0xA0 | (state_off ? (f[0] & 0x0F) : 0));
        dir_checksum(f);
        b = nx;
    }
    savedata_written();
}

/* B0 functions; returns 1 when handled */
int cardfs_call(PsxCpu *c, uint32_t n)
{
    uint32_t a0 = c->r[4], a1 = c->r[5], a2 = c->r[6];
    char path[64], path2[64];
    switch (n) {
    case 0x32:                                                      /* open(name, mode) */
        ram_str(a0, path, sizeof path);
        c->r[2] = (uint32_t)fs_open(path, a1);
        if (g_log_fs > 0) { g_log_fs--; logf_("cardfs: open(%s, %x) = %d\n", path, (unsigned)a1, (int)c->r[2]); }
        return 1;
    case 0x33:                                                      /* lseek(fd, off, whence) */
        if ((int)a0 < 0 || a0 >= NFD || !g_fcb[a0].used) { c->r[2] = 0xFFFFFFFFu; return 1; }
        g_fcb[a0].pos = a2 == 1 ? g_fcb[a0].pos + a1 : a1;
        c->r[2] = g_fcb[a0].pos;
        return 1;
    case 0x34: c->r[2] = (uint32_t)fs_rw((int)a0, a1, a2, 0); return 1;   /* read(fd, dst, len) */
    case 0x35: c->r[2] = (uint32_t)fs_rw((int)a0, a1, a2, 1);             /* write(fd, src, len) */
        if (g_log_fs > 0) { g_log_fs--; logf_("cardfs: write(%d, %x) = %d\n", (int)a0, (unsigned)a2, (int)c->r[2]); }
        return 1;
    case 0x36:                                                      /* close(fd) */
        if (a0 < NFD) g_fcb[a0].used = 0;
        c->r[2] = a0;
        return 1;
    case 0x41:                                                      /* format(device) */
        ram_str(a0, path, sizeof path);
        logf_("cardfs: format(%s)\n", path);
        if (!card_name(path)) { c->r[2] = 0; return 1; }
        for (int b = 1; b < 16; b++) {
            uint8_t *f = dirf(b);
            memset(f, 0, 128); f[0] = 0xA0; f[8] = f[9] = 0xFF; dir_checksum(f);
        }
        savedata_written();
        c->r[2] = 1;
        return 1;
    case 0x42: {                                                    /* firstfile(pattern, direntry) */
        ram_str(a0, path, sizeof path);
        const char *pat = card_name(path);
        if (!pat) { c->r[2] = 0; return 1; }
        strncpy(g_find_pat, pat, sizeof g_find_pat - 1);
        c->r[2] = find_from(1, a1);
        if (g_log_fs > 0) { g_log_fs--; logf_("cardfs: firstfile(%s) = %s\n", path, c->r[2] ? "found" : "none"); }
        return 1;
    }
    case 0x43: c->r[2] = find_from(g_find_next, a0); return 1;     /* nextfile(direntry) */
    case 0x44: {                                                    /* rename(old, new) */
        ram_str(a0, path, sizeof path); ram_str(a1, path2, sizeof path2);
        const char *o = card_name(path), *nn = card_name(path2);
        int b = o && nn ? find_file(o) : 0;
        if (!b || find_file(nn)) { c->r[2] = 0; return 1; }
        uint8_t *f = dirf(b);
        memset(f + 0x0A, 0, 20);
        strncpy((char *)f + 0x0A, nn, 20);
        dir_checksum(f);
        savedata_written();
        c->r[2] = 1;
        return 1;
    }
    case 0x45: {                                                    /* erase(name) */
        ram_str(a0, path, sizeof path);
        const char *nm = card_name(path);
        int b = nm ? find_file(nm) : 0;
        if (b) free_chain(b, 1);
        if (g_log_fs > 0) { g_log_fs--; logf_("cardfs: erase(%s) = %d\n", path, b != 0); }
        c->r[2] = b != 0;
        return 1;
    }
    case 0x46: c->r[2] = 0; return 1;                               /* undelete: not supported */
    }
    (void)a2;
    return 0;
}

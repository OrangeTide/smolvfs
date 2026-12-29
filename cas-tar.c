/* cas-tar.c : streaming tar reader (ustar / pax / GNU) */
/* Copyright (c) 2026 Jon Mayo <jon@rm-f.net>
 * Licensed under BSD-2-Clause-Patent OR MIT */

#include "cas-tar.h"

#include <stdlib.h>
#include <string.h>

#define TAR_BLOCK 512
#define TAR_INBUF 65536
#define TAR_LONGNAME_MAX (1u << 20)   /* cap on a GNU 'L'/'K' name */
#define TAR_PAX_MAX (16u << 20)       /* cap on a pax header block */

struct cas_tar {
    cas_tar_read_fn readfn;
    void *ctx;

    unsigned char inbuf[TAR_INBUF];
    size_t in_len, in_pos;
    int in_eof;

    /* Pending extended-header fields for the next real entry. */
    char *pname, *plink;
    uint64_t psize;
    int have_psize, pxattrs;

    /* The current entry's owned strings and unread data. */
    char *cur_name, *cur_link;
    uint64_t remaining, pad;
    int ended;
};

/****************************************************************
 * Buffered input
 ****************************************************************/

/* Returns 1 if data is available in inbuf, 0 at EOF, -1 on error. */
static int
fill(struct cas_tar *t)
{
    if (t->in_pos < t->in_len)
        return 1;
    if (t->in_eof)
        return 0;

    long n = t->readfn(t->ctx, t->inbuf, sizeof t->inbuf);

    if (n < 0)
        return -1;
    if (n == 0) {
        t->in_eof = 1;
        return 0;
    }
    t->in_len = (size_t)n;
    t->in_pos = 0;
    return 1;
}

static long
rd_some(struct cas_tar *t, unsigned char *buf, size_t cap)
{
    int r = fill(t);

    if (r <= 0)
        return r;

    size_t avail = t->in_len - t->in_pos;

    if (avail > cap)
        avail = cap;
    memcpy(buf, t->inbuf + t->in_pos, avail);
    t->in_pos += avail;
    return (long)avail;
}

static int
rd_exact(struct cas_tar *t, unsigned char *buf, size_t n)
{
    size_t got = 0;

    while (got < n) {
        long r = rd_some(t, buf + got, n - got);

        if (r <= 0)
            return -1;
        got += (size_t)r;
    }
    return 0;
}

/* Read up to n bytes; a short count means EOF, -1 means error. */
static long
rd_upto(struct cas_tar *t, unsigned char *buf, size_t n)
{
    size_t got = 0;

    while (got < n) {
        long r = rd_some(t, buf + got, n - got);

        if (r < 0)
            return -1;
        if (r == 0)
            break;
        got += (size_t)r;
    }
    return (long)got;
}

static int
skip(struct cas_tar *t, uint64_t n)
{
    unsigned char buf[8192];

    while (n > 0) {
        size_t want = n > sizeof buf ? sizeof buf : (size_t)n;

        if (rd_exact(t, buf, want) != 0)
            return -1;
        n -= want;
    }
    return 0;
}

static int
skip_rest(struct cas_tar *t)
{
    if (t->remaining || t->pad) {
        if (skip(t, t->remaining + t->pad) != 0)
            return -1;
        t->remaining = t->pad = 0;
    }
    return 0;
}

/****************************************************************
 * Header field parsing
 ****************************************************************/

static int
parse_octal(const unsigned char *f, size_t len, uint64_t *out)
{
    size_t i = 0;
    uint64_t v = 0;

    if (len > 0 && (f[0] & 0x80)) {             /* base-256, GNU */
        for (i = 0; i < len; i++) {
            unsigned char c = f[i];

            if (i == 0)
                c &= 0x7f;
            if (v > (UINT64_MAX >> 8))
                return -1;
            v = (v << 8) | c;
        }
        *out = v;
        return 0;
    }
    while (i < len && (f[i] == ' ' || f[i] == '\0'))
        i++;
    for (; i < len; i++) {
        unsigned char c = f[i];

        if (c == '\0' || c == ' ')
            break;
        if (c < '0' || c > '7')
            return -1;
        if (v > (UINT64_MAX - 7) / 8)
            return -1;
        v = v * 8 + (uint64_t)(c - '0');
    }
    *out = v;
    return 0;
}

static char *
dup_field(const unsigned char *f, size_t len)
{
    size_t n = 0;

    while (n < len && f[n] != '\0')
        n++;

    char *p = malloc(n + 1);

    if (!p)
        return NULL;
    memcpy(p, f, n);
    p[n] = '\0';
    return p;
}

static char *
dup_n(const void *s, size_t n)
{
    char *p = malloc(n + 1);

    if (!p)
        return NULL;
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

/* Parse a block of pax records into the pending slot.  global records
 * are ignored for everything the reader tracks per entry. */
static int
pax_apply(struct cas_tar *t, const unsigned char *data, size_t len, int global)
{
    size_t off = 0;

    while (off < len) {
        size_t sp = off, rlen = 0;
        int ndigits = 0;

        while (sp < len && data[sp] >= '0' && data[sp] <= '9') {
            rlen = rlen * 10 + (size_t)(data[sp] - '0');
            sp++;
            if (++ndigits > 10)
                return -1;
        }
        if (ndigits == 0 || sp >= len || data[sp] != ' ' || rlen == 0 ||
            off + rlen > len)
            return -1;

        const unsigned char *rec = data + off + ndigits + 1;
        size_t reclen = rlen - (size_t)(ndigits + 1);

        if (reclen > 0 && rec[reclen - 1] == '\n')
            reclen--;

        const unsigned char *eq = memchr(rec, '=', reclen);

        if (!eq)
            return -1;

        size_t klen = (size_t)(eq - rec);
        const unsigned char *val = eq + 1;
        size_t vlen = reclen - klen - 1;

        if (memchr(val, '\0', vlen) != NULL)
            return -1;
        if (!global && klen == 4 && memcmp(rec, "path", 4) == 0) {
            free(t->pname);
            t->pname = dup_n(val, vlen);
            if (!t->pname)
                return -1;
        } else if (!global && klen == 8 && memcmp(rec, "linkpath", 8) == 0) {
            free(t->plink);
            t->plink = dup_n(val, vlen);
            if (!t->plink)
                return -1;
        } else if (!global && klen == 4 && memcmp(rec, "size", 4) == 0) {
            uint64_t v = 0;

            for (size_t i = 0; i < vlen; i++) {
                if (val[i] < '0' || val[i] > '9')
                    return -1;
                v = v * 10 + (uint64_t)(val[i] - '0');
            }
            t->psize = v;
            t->have_psize = 1;
        } else if (klen >= 13 && memcmp(rec, "SCHILY.xattr.", 13) == 0) {
            t->pxattrs++;
        } else if (klen >= 10 && memcmp(rec, "GNU.sparse", 10) == 0) {
            return -1;                          /* sparse files unsupported */
        }
        off += rlen;
    }
    return 0;
}

/* Read a whole extended-header block of `size` bytes (plus padding) into
 * a fresh buffer.  Returns NULL on a cap breach or error. */
static unsigned char *
read_block(struct cas_tar *t, uint64_t size, size_t cap)
{
    if (size > cap)
        return NULL;

    unsigned char *buf = malloc((size_t)size + 1);

    if (!buf)
        return NULL;
    if (size > 0 && rd_exact(t, buf, (size_t)size) != 0) {
        free(buf);
        return NULL;
    }
    buf[size] = '\0';

    uint64_t pad = (TAR_BLOCK - (size % TAR_BLOCK)) % TAR_BLOCK;

    if (pad && skip(t, pad) != 0) {
        free(buf);
        return NULL;
    }
    return buf;
}

/****************************************************************
 * Public reader
 ****************************************************************/

struct cas_tar *
cas_tar_open(cas_tar_read_fn read_fn, void *ctx)
{
    struct cas_tar *t = calloc(1, sizeof *t);

    if (!t)
        return NULL;
    t->readfn = read_fn;
    t->ctx = ctx;
    return t;
}

void
cas_tar_free(struct cas_tar *t)
{
    if (!t)
        return;
    free(t->pname);
    free(t->plink);
    free(t->cur_name);
    free(t->cur_link);
    free(t);
}

static int
type_of(int flag, enum cas_tar_type *out)
{
    switch (flag) {
    case '0': case '\0': *out = CAS_TAR_REG; return 0;
    case '5': *out = CAS_TAR_DIR; return 0;
    case '2': *out = CAS_TAR_SYMLINK; return 0;
    case '1': *out = CAS_TAR_HARDLINK; return 0;
    case '3': *out = CAS_TAR_CHR; return 0;
    case '4': *out = CAS_TAR_BLK; return 0;
    case '6': *out = CAS_TAR_FIFO; return 0;
    case 's': *out = CAS_TAR_SOCK; return 0;
    default: return -1;
    }
}

int
cas_tar_next(struct cas_tar *t, struct cas_tar_ent *e)
{
    unsigned char hdr[TAR_BLOCK];
    int zero_blocks = 0;

    memset(e, 0, sizeof *e);
    if (t->ended)
        return 0;
    if (skip_rest(t) != 0)
        return -1;

    free(t->cur_name);
    free(t->cur_link);
    t->cur_name = t->cur_link = NULL;

    for (;;) {
        long n = rd_upto(t, hdr, sizeof hdr);

        if (n < 0)
            return -1;
        if (n == 0) {                   /* clean EOF at a block boundary */
            t->ended = 1;
            return 0;
        }
        if (n != TAR_BLOCK)
            return -1;

        int allzero = 1;

        for (int i = 0; i < TAR_BLOCK; i++)
            if (hdr[i]) {
                allzero = 0;
                break;
            }
        if (allzero) {
            if (++zero_blocks >= 2) {
                t->ended = 1;
                return 0;
            }
            continue;
        }
        zero_blocks = 0;

        uint64_t stored, sum = 0;

        if (parse_octal(hdr + 148, 8, &stored) != 0)
            return -1;
        for (int i = 0; i < TAR_BLOCK; i++)
            sum += (i >= 148 && i < 156) ? ' ' : hdr[i];
        if (sum != stored)
            return -1;

        uint64_t size, mode, uid, gid, maj, min_;

        if (parse_octal(hdr + 100, 8, &mode) != 0 ||
            parse_octal(hdr + 108, 8, &uid) != 0 ||
            parse_octal(hdr + 116, 8, &gid) != 0 ||
            parse_octal(hdr + 124, 12, &size) != 0 ||
            parse_octal(hdr + 329, 8, &maj) != 0 ||
            parse_octal(hdr + 337, 8, &min_) != 0)
            return -1;

        int flag = hdr[156];
        int is_ustar = memcmp(hdr + 257, "ustar", 5) == 0;
        char *name = dup_field(hdr, 100);

        if (!name)
            return -1;
        if (is_ustar && hdr[345] != '\0') {
            char *prefix = dup_field(hdr + 345, 155);
            char *joined = NULL;

            if (prefix) {
                size_t pl = strlen(prefix), nl = strlen(name);

                joined = malloc(pl + 1 + nl + 1);
                if (joined) {
                    memcpy(joined, prefix, pl);
                    joined[pl] = '/';
                    memcpy(joined + pl + 1, name, nl + 1);
                }
            }
            free(prefix);
            free(name);
            if (!joined)
                return -1;
            name = joined;
        }
        char *linkname = dup_field(hdr + 157, 100);

        if (!linkname) {
            free(name);
            return -1;
        }

        /* Extended headers carry data for the NEXT entry. */
        if (flag == 'x' || flag == 'g') {
            unsigned char *data = read_block(t, size, TAR_PAX_MAX);
            int rc = data ? pax_apply(t, data, (size_t)size, flag == 'g') : -1;

            free(data);
            free(name);
            free(linkname);
            if (rc != 0)
                return -1;
            if (flag == 'g') {
                free(t->pname);
                t->pname = NULL;
                free(t->plink);
                t->plink = NULL;
                t->have_psize = 0;
            }
            continue;
        }
        if (flag == 'L' || flag == 'K') {
            unsigned char *data = read_block(t, size, TAR_LONGNAME_MAX);

            free(name);
            free(linkname);
            if (!data)
                return -1;
            if (flag == 'L') {
                free(t->pname);
                t->pname = (char *)data;
            } else {
                free(t->plink);
                t->plink = (char *)data;
            }
            continue;
        }

        enum cas_tar_type type;

        if (type_of(flag, &type) != 0) {
            free(name);
            free(linkname);
            return -1;
        }

        /* Real entry: an extended path or linkpath overrides the header. */
        t->cur_name = t->pname ? t->pname : name;
        if (t->pname)
            free(name);
        t->pname = NULL;
        t->cur_link = t->plink ? t->plink : linkname;
        if (t->plink)
            free(linkname);
        t->plink = NULL;

        uint64_t esize = t->have_psize ? t->psize : size;

        t->have_psize = 0;

        e->type = type;
        e->name = t->cur_name;
        e->linkname = t->cur_link;
        e->size = esize;
        e->mode = (unsigned)(mode & 07777);
        e->uid = (unsigned)uid;
        e->gid = (unsigned)gid;
        e->devmajor = (unsigned)maj;
        e->devminor = (unsigned)min_;
        e->xattrs = t->pxattrs;
        t->pxattrs = 0;

        t->remaining = esize;
        t->pad = (TAR_BLOCK - (esize % TAR_BLOCK)) % TAR_BLOCK;
        return 1;
    }
}

long
cas_tar_data(struct cas_tar *t, void *buf, size_t cap)
{
    if (t->remaining == 0)
        return 0;

    size_t want = cap;

    if ((uint64_t)want > t->remaining)
        want = (size_t)t->remaining;

    long r = rd_some(t, buf, want);

    if (r <= 0)
        return -1;                      /* EOF mid-data is a corrupt archive */
    t->remaining -= (uint64_t)r;
    if (t->remaining == 0 && t->pad) {
        if (skip(t, t->pad) != 0)
            return -1;
        t->pad = 0;
    }
    return r;
}

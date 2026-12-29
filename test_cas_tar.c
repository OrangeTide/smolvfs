/* test_cas_tar.c : unit tests for the streaming tar reader */

#include "cas-tar.h"
#include "test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/****************************************************************
 * A hand-built tar archive in memory
 ****************************************************************/

struct ar {
    unsigned char *buf;
    size_t len, cap;
};

static void
ar_raw(struct ar *a, const unsigned char *p, size_t n)
{
    if (a->len + n > a->cap) {
        size_t cap = a->cap ? a->cap : 4096;

        while (cap < a->len + n)
            cap *= 2;

        unsigned char *nb = realloc(a->buf, cap);

        if (!nb)
            abort();
        a->buf = nb;
        a->cap = cap;
    }
    /* -fanalyzer (gcc 13 at -O0) reads this as a possible over-read of an
     * uninitialized buffer.  It is a false positive: every caller passes at
     * least n initialized bytes, but the analyzer cannot relate n, which a
     * caller derives from strlen, to the size of the buffer p points into.
     * Suppressed narrowly so make analyze stays clean; see cas-omap.c and
     * the analyze notes in the Makefile. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wanalyzer-use-of-uninitialized-value"
#pragma GCC diagnostic ignored "-Wanalyzer-out-of-bounds"
#endif
    memcpy(a->buf + a->len, p, n);
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
    a->len += n;
}

static void
put_octal(unsigned char *field, size_t len, uint64_t v)
{
    char tmp[32];

    snprintf(tmp, sizeof tmp, "%0*llo", (int)(len - 1), (unsigned long long)v);
    memcpy(field, tmp, len - 1);
    field[len - 1] = '\0';
}

/* Append one header block with the given fields. */
static void
ar_header(struct ar *a, const char *name, char typeflag, unsigned mode,
          uint64_t size, const char *linkname)
{
    unsigned char h[512];

    memset(h, 0, sizeof h);
    strncpy((char *)h, name, 100);
    put_octal(h + 100, 8, mode);
    put_octal(h + 108, 8, 0);
    put_octal(h + 116, 8, 0);
    put_octal(h + 124, 12, size);
    put_octal(h + 136, 12, 0);
    h[156] = (unsigned char)typeflag;
    if (linkname)
        strncpy((char *)h + 157, linkname, 100);
    memcpy(h + 257, "ustar", 5);
    h[263] = '0';
    h[264] = '0';

    memset(h + 148, ' ', 8);
    unsigned sum = 0;

    for (int i = 0; i < 512; i++)
        sum += h[i];

    char cs[8];

    snprintf(cs, sizeof cs, "%06o", sum & 0777777);
    memcpy(h + 148, cs, 6);
    h[154] = '\0';
    h[155] = ' ';
    ar_raw(a, h, 512);
}

/* Append a regular file with data, padded to a block. */
static void
ar_file(struct ar *a, const char *name, const char *data)
{
    size_t n = strlen(data);

    ar_header(a, name, '0', 0644, n, NULL);
    ar_raw(a, (const unsigned char *)data, n);
    size_t pad = (512 - (n % 512)) % 512;

    if (pad) {
        unsigned char z[512] = { 0 };

        ar_raw(a, z, pad);
    }
}

/* A GNU long-name ('L') header carrying the next entry's full name. */
static void
ar_longname(struct ar *a, const char *name)
{
    size_t n = strlen(name) + 1;

    ar_header(a, "././@LongLink", 'L', 0, n, NULL);
    ar_raw(a, (const unsigned char *)name, n);
    size_t pad = (512 - (n % 512)) % 512;

    if (pad) {
        unsigned char z[512] = { 0 };

        ar_raw(a, z, pad);
    }
}

static void
ar_end(struct ar *a)
{
    unsigned char z[1024] = { 0 };

    ar_raw(a, z, sizeof z);
}

/****************************************************************
 * A small-chunked read source, to stress the buffering
 ****************************************************************/

struct src {
    const unsigned char *p;
    size_t len, pos;
    size_t chunk;
};

static long
src_read(void *ctx, void *buf, size_t n)
{
    struct src *s = ctx;
    size_t avail = s->len - s->pos;

    if (avail == 0)
        return 0;
    if (n > s->chunk)
        n = s->chunk;
    if (n > avail)
        n = avail;
    memcpy(buf, s->p + s->pos, n);
    s->pos += n;
    return (long)n;
}

/****************************************************************
 * Tests
 ****************************************************************/

static void
test_basic(void)
{
    struct ar a = { 0 };

    ar_header(&a, "etc/", '5', 0755, 0, NULL);
    ar_file(&a, "etc/motd", "hello\n");
    ar_header(&a, "etc/link", '2', 0777, 0, "motd");
    ar_header(&a, "dev/null", '3', 0666, 0, NULL);
    ar_end(&a);

    struct src s = { a.buf, a.len, 0, 13 };   /* tiny reads */
    struct cas_tar *t = cas_tar_open(src_read, &s);

    ASSERT(t != NULL);

    struct cas_tar_ent e;

    ASSERT_INT_EQ(cas_tar_next(t, &e), 1);
    ASSERT_INT_EQ(e.type, CAS_TAR_DIR);
    ASSERT_STR_EQ(e.name, "etc/");
    ASSERT_INT_EQ((int)e.mode, 0755);

    ASSERT_INT_EQ(cas_tar_next(t, &e), 1);
    ASSERT_INT_EQ(e.type, CAS_TAR_REG);
    ASSERT_STR_EQ(e.name, "etc/motd");
    ASSERT_INT_EQ((int)e.size, 6);

    char data[16] = { 0 };
    long got = 0, r;

    while ((r = cas_tar_data(t, data + got, 1)) > 0)   /* one byte at a time */
        got += r;
    ASSERT_INT_EQ((int)r, 0);
    ASSERT_INT_EQ((int)got, 6);
    ASSERT(memcmp(data, "hello\n", 6) == 0);

    ASSERT_INT_EQ(cas_tar_next(t, &e), 1);
    ASSERT_INT_EQ(e.type, CAS_TAR_SYMLINK);
    ASSERT_STR_EQ(e.name, "etc/link");
    ASSERT_STR_EQ(e.linkname, "motd");

    ASSERT_INT_EQ(cas_tar_next(t, &e), 1);
    ASSERT_INT_EQ(e.type, CAS_TAR_CHR);
    ASSERT_STR_EQ(e.name, "dev/null");

    ASSERT_INT_EQ(cas_tar_next(t, &e), 0);   /* end */

    cas_tar_free(t);
    free(a.buf);
}

/* next() must skip the unread data of the previous entry. */
static void
test_skip_unread(void)
{
    struct ar a = { 0 };

    ar_file(&a, "a.txt", "aaaaaaaaaaaaaaaa");   /* 16 bytes, left unread */
    ar_file(&a, "b.txt", "bee");
    ar_end(&a);

    struct src s = { a.buf, a.len, 0, 512 };
    struct cas_tar *t = cas_tar_open(src_read, &s);
    struct cas_tar_ent e;

    ASSERT_INT_EQ(cas_tar_next(t, &e), 1);
    ASSERT_STR_EQ(e.name, "a.txt");
    /* read nothing */
    ASSERT_INT_EQ(cas_tar_next(t, &e), 1);
    ASSERT_STR_EQ(e.name, "b.txt");

    char data[8] = { 0 };
    long got = 0, r;

    while ((r = cas_tar_data(t, data + got, sizeof data - (size_t)got)) > 0)
        got += r;
    ASSERT_INT_EQ((int)got, 3);
    ASSERT(memcmp(data, "bee", 3) == 0);

    ASSERT_INT_EQ(cas_tar_next(t, &e), 0);
    cas_tar_free(t);
    free(a.buf);
}

/* A GNU long name overrides the truncated header name. */
static void
test_longname(void)
{
    char longname[200];

    memset(longname, 'x', sizeof longname);
    memcpy(longname, "deep/", 5);
    longname[sizeof longname - 1] = '\0';

    struct ar a = { 0 };

    ar_longname(&a, longname);
    ar_file(&a, "truncated-placeholder", "data");
    ar_end(&a);

    struct src s = { a.buf, a.len, 0, 7 };
    struct cas_tar *t = cas_tar_open(src_read, &s);
    struct cas_tar_ent e;

    ASSERT_INT_EQ(cas_tar_next(t, &e), 1);
    ASSERT_INT_EQ(e.type, CAS_TAR_REG);
    ASSERT_STR_EQ(e.name, longname);
    ASSERT_INT_EQ(cas_tar_next(t, &e), 0);

    cas_tar_free(t);
    free(a.buf);
}

/* A corrupt checksum is rejected. */
static void
test_bad_checksum(void)
{
    struct ar a = { 0 };

    ar_file(&a, "x", "y");
    a.buf[150] ^= 0xff;                 /* scribble on the checksum field */

    struct src s = { a.buf, a.len, 0, 512 };
    struct cas_tar *t = cas_tar_open(src_read, &s);
    struct cas_tar_ent e;

    ASSERT_INT_EQ(cas_tar_next(t, &e), -1);
    cas_tar_free(t);
    free(a.buf);
}

int
main(void)
{
    fprintf(stderr, "--- cas-tar tests ---\n");
    RUN(test_basic);
    RUN(test_skip_unread);
    RUN(test_longname);
    RUN(test_bad_checksum);
    TEST_REPORT();
}

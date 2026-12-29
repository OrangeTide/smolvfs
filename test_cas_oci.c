/* test_cas_oci.c : unit tests for the tar-layer applier */

#define _POSIX_C_SOURCE 200809L

#include "cas-oci.h"
#include "cas-tar.h"
#include "cas-layer.h"
#include "cas-tree.h"
#include "test.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char tmpdir[] = "/tmp/test_cas_oci_XXXXXX";

static void
cleanup(void)
{
    char cmd[512];

    snprintf(cmd, sizeof cmd, "rm -rf %s", tmpdir);
    if (system(cmd)) { /* best effort */ }
}

static struct cas *
make_store(const char *name)
{
    char depot[512];

    snprintf(depot, sizeof depot, "%s/%s", tmpdir, name);
    return cas_new(depot);
}

/****************************************************************
 * In-memory tar builder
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
put_octal(unsigned char *f, size_t len, unsigned long long v)
{
    char tmp[32];

    snprintf(tmp, sizeof tmp, "%0*llo", (int)(len - 1), v);
    memcpy(f, tmp, len - 1);
    f[len - 1] = '\0';
}

static void
ar_full(struct ar *a, const char *name, char typeflag, unsigned mode,
        size_t size, const char *linkname, unsigned maj, unsigned min_)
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
    put_octal(h + 329, 8, maj);
    put_octal(h + 337, 8, min_);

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

static void
ar_header(struct ar *a, const char *name, char type, unsigned mode,
          const char *linkname)
{
    ar_full(a, name, type, mode, 0, linkname, 0, 0);
}

static void
ar_file_mode(struct ar *a, const char *name, unsigned mode, const char *data)
{
    size_t n = strlen(data);

    ar_full(a, name, '0', mode, n, NULL, 0, 0);
    ar_raw(a, (const unsigned char *)data, n);
    size_t pad = (512 - (n % 512)) % 512;

    if (pad) {
        unsigned char z[512] = { 0 };

        ar_raw(a, z, pad);
    }
}

static void
ar_file(struct ar *a, const char *name, const char *data)
{
    size_t n = strlen(data);

    ar_full(a, name, '0', 0644, n, NULL, 0, 0);
    ar_raw(a, (const unsigned char *)data, n);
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

/* Read source feeding a tar reader, in small chunks. */
struct src {
    const unsigned char *p;
    size_t len, pos;
};

static long
src_read(void *ctx, void *buf, size_t n)
{
    struct src *s = ctx;
    size_t avail = s->len - s->pos;

    if (avail == 0)
        return 0;
    if (n > 17)
        n = 17;
    if (n > avail)
        n = avail;
    memcpy(buf, s->p + s->pos, n);
    s->pos += n;
    return (long)n;
}

/* Apply one built archive onto L as a layer, gathering stats if asked. */
static int
apply_s(struct cas_layer *L, struct ar *a, int flags,
        struct cas_oci_stats *stats)
{
    struct src s = { a->buf, a->len, 0 };
    struct cas_tar *t = cas_tar_open(src_read, &s);
    int rc = cas_oci_apply_layer(L, t, flags, 0, stats);

    cas_tar_free(t);
    return rc;
}

/* Apply one built archive onto L as a layer. */
static int
apply(struct cas_layer *L, struct ar *a, int flags)
{
    return apply_s(L, a, flags, NULL);
}

/****************************************************************
 * Read-back helpers
 ****************************************************************/

static int
read_eq(struct cas_tree *ct, const char *root, const char *path,
        const char *want)
{
    void *buf = NULL;
    size_t len = 0;

    if (cas_tree_readfile(ct, root, path, &buf, &len) != CAS_OK)
        return 0;

    int ok = len == strlen(want) && memcmp(buf, want, len) == 0;

    free(buf);
    return ok;
}

static int
exists(struct cas_tree *ct, const char *root, const char *path)
{
    struct cas_tree_loc loc;

    return cas_tree_resolve(ct, root, path, CAS_TREE_RESOLVE_NOFOLLOW,
                            &loc) == CAS_OK;
}

static int
type_at(struct cas_tree *ct, const char *root, const char *path)
{
    struct cas_tree_loc loc;

    if (cas_tree_resolve(ct, root, path, CAS_TREE_RESOLVE_NOFOLLOW,
                         &loc) != CAS_OK)
        return 0;
    return loc.mode & CAS_TREE_S_IFMT;
}

/****************************************************************
 * Tests
 ****************************************************************/

static void
test_overlay_stack(void)
{
    struct cas *store = make_store("overlay");
    struct cas_tree *ct = cas_tree_new(store);
    struct cas_layer *L = cas_layer_new(ct, CAS_LAYER_FOLLOW_SYMLINKS);

    struct ar l0 = { 0 };

    ar_header(&l0, "etc/", '5', 0755, NULL);
    ar_file(&l0, "etc/motd", "v1");
    ar_file(&l0, "etc/keep", "k");
    ar_header(&l0, "data/", '5', 0755, NULL);
    ar_file(&l0, "data/a", "1");
    ar_file(&l0, "data/b", "2");
    ar_header(&l0, "link", '2', 0777, "etc/motd");
    ar_end(&l0);

    struct ar l1 = { 0 };

    ar_file(&l1, "etc/motd", "v2");                  /* modify */
    ar_header(&l1, "etc/.wh.keep", '0', 0644, NULL); /* whiteout */
    ar_header(&l1, "data/.wh..wh..opq", '0', 0644, NULL); /* opaque */
    ar_file(&l1, "data/c", "3");                     /* new */
    ar_end(&l1);

    cas_layer_begin(L);
    ASSERT_INT_EQ(apply(L, &l0, CAS_OCI_WHITEOUTS), CAS_OK);
    cas_layer_begin(L);
    ASSERT_INT_EQ(apply(L, &l1, CAS_OCI_WHITEOUTS), CAS_OK);

    char root[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_layer_commit(L, root), CAS_OK);

    ASSERT(read_eq(ct, root, "etc/motd", "v2"));     /* modified */
    ASSERT(!exists(ct, root, "etc/keep"));           /* whited out */
    ASSERT(!exists(ct, root, "data/a"));             /* opaque dropped */
    ASSERT(!exists(ct, root, "data/b"));
    ASSERT(read_eq(ct, root, "data/c", "3"));        /* survived opaque */
    ASSERT(read_eq(ct, root, "link", "v2"));         /* symlink follows */

    cas_layer_free(L);
    free(l0.buf);
    free(l1.buf);
    cas_tree_free(ct);
    cas_free(store);
}

/* Without the flag, a ".wh." name is just a file. */
static void
test_plain_import(void)
{
    struct cas *store = make_store("plain");
    struct cas_tree *ct = cas_tree_new(store);
    struct cas_layer *L = cas_layer_new(ct, 0);

    struct ar a = { 0 };

    ar_file(&a, "normal", "n");
    ar_header(&a, "etc/.wh.x", '0', 0644, NULL);
    ar_end(&a);

    cas_layer_begin(L);
    ASSERT_INT_EQ(apply(L, &a, 0), CAS_OK);

    char root[CAS_HASH_HEX + 1];

    cas_layer_commit(L, root);

    ASSERT(read_eq(ct, root, "normal", "n"));
    ASSERT(exists(ct, root, "etc/.wh.x"));           /* a literal file */
    ASSERT_INT_EQ(type_at(ct, root, "etc/.wh.x"), CAS_TREE_S_IFREG);

    cas_layer_free(L);
    free(a.buf);
    cas_tree_free(ct);
    cas_free(store);
}

static void
test_hardlink(void)
{
    struct cas *store = make_store("hard");
    struct cas_tree *ct = cas_tree_new(store);
    struct cas_layer *L = cas_layer_new(ct, CAS_LAYER_FOLLOW_SYMLINKS);

    struct ar a = { 0 };

    ar_file(&a, "f", "content");
    ar_header(&a, "g", '1', 0644, "f");              /* hard link to f */
    ar_end(&a);

    cas_layer_begin(L);
    ASSERT_INT_EQ(apply(L, &a, CAS_OCI_WHITEOUTS), CAS_OK);

    char root[CAS_HASH_HEX + 1];

    cas_layer_commit(L, root);

    ASSERT(read_eq(ct, root, "f", "content"));
    ASSERT(read_eq(ct, root, "g", "content"));

    struct cas_tree_loc lf, lg;

    cas_tree_resolve(ct, root, "f", 0, &lf);
    cas_tree_resolve(ct, root, "g", 0, &lg);
    ASSERT_STR_EQ(lf.hash, lg.hash);                 /* one blob */

    cas_layer_free(L);
    free(a.buf);
    cas_tree_free(ct);
    cas_free(store);
}

static void
test_special_files(void)
{
    struct cas *store = make_store("special");
    struct cas_tree *ct = cas_tree_new(store);
    struct cas_layer *L = cas_layer_new(ct, 0);

    struct ar a = { 0 };

    ar_full(&a, "dev/null", '3', 0666, 0, NULL, 1, 3);   /* char device */
    ar_header(&a, "run/fifo", '6', 0644, NULL);          /* fifo */
    ar_end(&a);

    cas_layer_begin(L);
    ASSERT_INT_EQ(apply(L, &a, 0), CAS_OK);

    char root[CAS_HASH_HEX + 1];

    cas_layer_commit(L, root);

    ASSERT_INT_EQ(type_at(ct, root, "dev/null"), CAS_TREE_S_IFCHR);
    ASSERT_INT_EQ(type_at(ct, root, "run/fifo"), CAS_TREE_S_IFIFO);

    cas_layer_free(L);
    free(a.buf);
    cas_tree_free(ct);
    cas_free(store);
}

/* A ".." in a member path is refused. */
static void
test_dotdot_rejected(void)
{
    struct cas *store = make_store("dotdot");
    struct cas_tree *ct = cas_tree_new(store);
    struct cas_layer *L = cas_layer_new(ct, 0);

    struct ar a = { 0 };

    ar_file(&a, "../evil", "x");
    ar_end(&a);

    cas_layer_begin(L);
    ASSERT_INT_EQ(apply(L, &a, 0), CAS_ERR);

    cas_layer_free(L);
    free(a.buf);
    cas_tree_free(ct);
    cas_free(store);
}

/* A stats struct accumulates every member kind across a layer. */
static void
test_stats(void)
{
    struct cas *store = make_store("stats");
    struct cas_tree *ct = cas_tree_new(store);
    struct cas_layer *L = cas_layer_new(ct, CAS_LAYER_FOLLOW_SYMLINKS);

    struct ar a = { 0 };

    ar_header(&a, "etc/", '5', 0755, NULL);              /* dir */
    ar_header(&a, "data/", '5', 0755, NULL);             /* dir */
    ar_header(&a, "dev/", '5', 0755, NULL);              /* dir */
    ar_file(&a, "etc/f", "content");                     /* file */
    ar_file_mode(&a, "etc/suidbin", 04755, "bin");       /* file + suid */
    ar_header(&a, "etc/link", '2', 0777, "f");           /* symlink */
    ar_full(&a, "dev/null", '3', 0666, 0, NULL, 1, 3);   /* char device */
    ar_header(&a, "p", '6', 0644, NULL);                 /* fifo */
    ar_header(&a, "etc/f2", '1', 0644, "etc/f");         /* hard link */
    ar_header(&a, "etc/.wh.gone", '0', 0644, NULL);      /* whiteout */
    ar_header(&a, "data/.wh..wh..opq", '0', 0644, NULL); /* opaque */
    ar_end(&a);

    struct cas_oci_stats s;

    memset(&s, 0, sizeof s);
    cas_layer_begin(L);
    ASSERT_INT_EQ(apply_s(L, &a, CAS_OCI_WHITEOUTS, &s), CAS_OK);

    ASSERT_INT_EQ((int)s.entries, 11);
    ASSERT_INT_EQ((int)s.dirs, 3);
    ASSERT_INT_EQ((int)s.files, 2);
    ASSERT_INT_EQ((int)s.symlinks, 1);
    ASSERT_INT_EQ((int)s.devices, 1);
    ASSERT_INT_EQ((int)s.fifos, 1);
    ASSERT_INT_EQ((int)s.hardlinks, 1);
    ASSERT_INT_EQ((int)s.whiteouts, 1);
    ASSERT_INT_EQ((int)s.opaque, 1);
    ASSERT_INT_EQ((int)s.suid, 1);
    ASSERT_INT_EQ((int)s.nonroot, 0);
    ASSERT_INT_EQ((int)s.xattrs, 0);

    /* A second layer accumulates into the same struct rather than
     * resetting it. */
    struct ar b = { 0 };

    ar_file(&b, "etc/g", "more");
    ar_end(&b);

    cas_layer_begin(L);
    ASSERT_INT_EQ(apply_s(L, &b, CAS_OCI_WHITEOUTS, &s), CAS_OK);
    ASSERT_INT_EQ((int)s.files, 3);
    ASSERT_INT_EQ((int)s.entries, 12);

    cas_layer_free(L);
    free(a.buf);
    free(b.buf);
    cas_tree_free(ct);
    cas_free(store);
}

/* A relative symlink target that climbs above the image root is refused;
 * an in-root relative target and an absolute target are kept. */
static void
test_symlink_escape(void)
{
    struct cas *store = make_store("symesc");
    struct cas_tree *ct = cas_tree_new(store);
    struct cas_layer *L = cas_layer_new(ct, CAS_LAYER_FOLLOW_SYMLINKS);

    struct ar bad = { 0 };

    ar_header(&bad, "a/b/link", '2', 0777, "../../../etc");  /* escapes */
    ar_end(&bad);

    cas_layer_begin(L);
    ASSERT_INT_EQ(apply(L, &bad, 0), CAS_ERR);

    struct ar ok = { 0 };

    ar_header(&ok, "a/b/rel", '2', 0777, "../c");            /* in-root */
    ar_header(&ok, "abs", '2', 0777, "/usr/lib");            /* absolute */
    ar_end(&ok);

    char root[CAS_HASH_HEX + 1];

    cas_layer_begin(L);
    ASSERT_INT_EQ(apply(L, &ok, 0), CAS_OK);
    ASSERT_INT_EQ(cas_layer_commit(L, root), CAS_OK);

    cas_layer_free(L);
    free(bad.buf);
    free(ok.buf);
    cas_tree_free(ct);
    cas_free(store);
}

int
main(void)
{
    if (!mkdtemp(tmpdir)) {
        perror("mkdtemp");
        return 1;
    }
    atexit(cleanup);

    fprintf(stderr, "--- cas-oci tests ---\n");
    RUN(test_overlay_stack);
    RUN(test_plain_import);
    RUN(test_hardlink);
    RUN(test_special_files);
    RUN(test_dotdot_rejected);
    RUN(test_symlink_escape);
    RUN(test_stats);
    TEST_REPORT();
}

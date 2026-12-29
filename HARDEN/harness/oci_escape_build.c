/* HARDEN harness builder: feed cas_oci_apply_layer a tar whose single
 * member carries a path that escapes the image root with "..", and report
 * whether the apply accepted it.
 *
 * The defence under test is normalize_rel in cas-oci.c, which refuses any
 * ".." path component so no applied member lands outside the layer root
 * (H-086).  With the guard present the apply returns a CAS error and
 * nothing is created; with it removed a member named "../pwned" is applied
 * as a child named ".." at the root, the escape vector a later export would
 * follow out of the destination.
 *
 * Exercises the real cas-tar reader and cas-oci applier end to end over an
 * in-memory ustar stream; see oci_escape.sh and README.md.
 *
 * Exit 0 and print "refused" when the apply returns non-OK (guard present).
 * Exit 1 and print "ACCEPTED" when the apply returns CAS_OK (guard gone). */

#include "cas.h"
#include "cas-tree.h"
#include "cas-layer.h"
#include "cas-tar.h"
#include "cas-oci.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- a minimal in-memory ustar writer ---- */

static unsigned char *buf;
static size_t len, cap;

static void
put(const unsigned char *p, size_t n)
{
    if (len + n > cap) {
        size_t c = cap ? cap : 4096;

        while (c < len + n)
            c *= 2;
        unsigned char *nb = realloc(buf, c);

        if (!nb) {
            fprintf(stderr, "oom\n");
            exit(2);
        }
        buf = nb;
        cap = c;
    }
    memcpy(buf + len, p, n);
    len += n;
}

static void
octal(unsigned char *field, size_t n, unsigned long long v)
{
    char tmp[32];

    snprintf(tmp, sizeof tmp, "%0*llo", (int)(n - 1), v);
    memcpy(field, tmp, n - 1);
    field[n - 1] = '\0';
}

/* Append one member: a regular file (typeflag '0', body `data`) or, when
 * `link` is non-NULL, a symlink (typeflag '2', target `link`). */
static void
member(const char *name, char typeflag, const char *link, const char *data)
{
    unsigned char h[512];
    size_t dlen = typeflag == '2' ? 0 : strlen(data);

    memset(h, 0, sizeof h);
    strncpy((char *)h, name, 100);
    octal(h + 100, 8, 0644);         /* mode */
    octal(h + 108, 8, 0);            /* uid */
    octal(h + 116, 8, 0);            /* gid */
    octal(h + 124, 12, dlen);        /* size */
    octal(h + 136, 12, 0);           /* mtime */
    h[156] = (unsigned char)typeflag;
    if (link)
        strncpy((char *)h + 157, link, 100);
    memcpy(h + 257, "ustar", 5);
    h[263] = '0';
    h[264] = '0';

    unsigned sum = 0;

    memset(h + 148, ' ', 8);         /* checksum field counts as spaces */
    for (int i = 0; i < 512; i++)
        sum += h[i];
    octal(h + 148, 7, sum);          /* 6 octal digits, NUL at 154 */
    h[155] = ' ';

    put(h, 512);

    if (dlen) {
        unsigned char blk[512];

        memset(blk, 0, sizeof blk);
        memcpy(blk, data, dlen);
        put(blk, 512);               /* body padded to one block */
    }
}

static void
end(void)
{
    unsigned char zero[1024];

    memset(zero, 0, sizeof zero);
    put(zero, sizeof zero);
}

/* ---- a read callback over the built buffer ---- */

struct src { size_t pos; };

static long
src_read(void *ctx, void *out, size_t n)
{
    struct src *s = ctx;
    size_t avail = len - s->pos;

    if (avail == 0)
        return 0;
    if (n > avail)
        n = avail;
    memcpy(out, buf + s->pos, n);
    s->pos += n;
    return (long)n;
}

int
main(int argc, char **argv)
{
    if (argc != 3 && argc != 4) {
        fprintf(stderr, "usage: %s <depot> <member-name> [symlink-target]\n",
                argv[0]);
        return 2;
    }

    if (argc == 4)
        member(argv[2], '2', argv[3], "");   /* symlink; target may escape */
    else
        member(argv[2], '0', NULL, "owned"); /* regular file */
    end();

    struct cas *store = cas_new(argv[1]);
    struct cas_tree *ct = store ? cas_tree_new(store) : NULL;
    struct cas_layer *L = ct ? cas_layer_new(ct, CAS_LAYER_FOLLOW_SYMLINKS)
                             : NULL;

    if (!L) {
        fprintf(stderr, "setup failed\n");
        return 2;
    }

    struct src s = { 0 };
    struct cas_tar *t = cas_tar_open(src_read, &s);

    if (!t) {
        fprintf(stderr, "tar open failed\n");
        return 2;
    }

    cas_layer_begin(L);

    int rc = cas_oci_apply_layer(L, t, 0, 0, NULL);

    cas_tar_free(t);
    cas_layer_free(L);
    cas_tree_free(ct);
    cas_free(store);
    free(buf);

    if (rc == CAS_OK) {
        printf("ACCEPTED: apply took member '%s' (escape guard gone)\n",
               argv[2]);
        return 1;
    }
    printf("refused\n");
    return 0;
}

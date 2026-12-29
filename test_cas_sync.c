/* test_cas_sync.c : unit tests for tree diff and missing-object sync */

#define _POSIX_C_SOURCE 200809L

#include "cas-sync.h"
#include "cas-layer.h"
#include "cas-tree.h"
#include "cas-pack.h"
#include "cas-codec.h"
#include "cas.h"
#include "test.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char tmpdir[] = "/tmp/test_cas_sync_XXXXXX";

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

static void
put_file(struct cas_layer *L, const char *path, const char *data, int perm)
{
    struct cas_layer_ent e;

    memset(&e, 0, sizeof e);
    e.mode = CAS_TREE_S_IFREG | perm;
    e.data = data;
    e.datalen = strlen(data);
    ASSERT_INT_EQ(cas_layer_upsert(L, path, &e), CAS_OK);
}

static void
put_dir(struct cas_layer *L, const char *path, int perm)
{
    struct cas_layer_ent e;

    memset(&e, 0, sizeof e);
    e.mode = CAS_TREE_S_IFDIR | perm;
    ASSERT_INT_EQ(cas_layer_upsert(L, path, &e), CAS_OK);
}

static void
put_link(struct cas_layer *L, const char *path, const char *target)
{
    struct cas_layer_ent e;

    memset(&e, 0, sizeof e);
    e.mode = CAS_TREE_S_IFLNK | 0777;
    e.symlink = target;
    ASSERT_INT_EQ(cas_layer_upsert(L, path, &e), CAS_OK);
}

/****************************************************************
 * A set of hashes, for checking missing-object invariants
 ****************************************************************/

struct hashvec {
    char (*v)[CAS_HASH_HEX + 1];
    size_t n, cap;
};

static int
hv_collect(const char *hash, void *ctx)
{
    struct hashvec *hv = ctx;

    if (hv->n == hv->cap) {
        hv->cap = hv->cap ? hv->cap * 2 : 16;
        hv->v = realloc(hv->v, hv->cap * sizeof *hv->v);
    }
    snprintf(hv->v[hv->n++], CAS_HASH_HEX + 1, "%s", hash);
    return CAS_OK;
}

static int
hv_has(const struct hashvec *hv, const char *hash)
{
    for (size_t i = 0; i < hv->n; i++)
        if (strcmp(hv->v[i], hash) == 0)
            return 1;
    return 0;
}

static void
hv_free(struct hashvec *hv)
{
    free(hv->v);
    hv->v = NULL;
    hv->n = hv->cap = 0;
}

static int
count_cb(enum cas_sync_op op, const char *path,
         const struct cas_tree_entry *e, void *ctx)
{
    (void)op;
    (void)path;
    (void)e;
    (*(int *)ctx)++;
    return CAS_OK;
}

/****************************************************************
 * Diff and apply
 ****************************************************************/

/* A diff applied to a layer open on the base reconstructs the new root,
 * across every kind of change. */
static void
test_diff_apply_roundtrip(void)
{
    struct cas *store = make_store("roundtrip");
    struct cas_tree *ct = cas_tree_new(store);

    struct cas_layer *la = cas_layer_new(ct, 0);
    char ra[CAS_HASH_HEX + 1];

    put_file(la, "same/f", "keep", 0644);
    put_file(la, "mod/f", "old", 0644);
    put_file(la, "del/f", "x", 0644);
    put_dir(la, "meta", 0755);
    put_file(la, "meta/g", "g", 0644);
    put_file(la, "swap", "r", 0644);
    put_link(la, "link", "same/f");
    ASSERT_INT_EQ(cas_layer_commit(la, ra), CAS_OK);
    cas_layer_free(la);

    struct cas_layer *lb = cas_layer_new(ct, 0);
    char rb[CAS_HASH_HEX + 1];

    put_file(lb, "same/f", "keep", 0644);       /* unchanged */
    put_file(lb, "mod/f", "new", 0644);         /* modified */
    /* no del: deleted */
    put_dir(lb, "meta", 0700);                   /* dir metadata change */
    put_file(lb, "meta/g", "g", 0644);
    put_file(lb, "swap/child", "c", 0644);       /* file -> directory */
    put_link(lb, "link", "same/f");              /* unchanged */
    put_file(lb, "add/h", "added", 0644);        /* new subtree */
    ASSERT_INT_EQ(cas_layer_commit(lb, rb), CAS_OK);
    cas_layer_free(lb);

    ASSERT(strcmp(ra, rb) != 0);

    struct cas_layer *L = cas_layer_open(ct, ra, 0);
    char rc[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_sync_apply(ct, ra, rb, L), CAS_OK);
    ASSERT_INT_EQ(cas_layer_commit(L, rc), CAS_OK);
    cas_layer_free(L);

    ASSERT_STR_EQ(rc, rb);               /* reconstructed exactly */

    cas_tree_free(ct);
    cas_free(store);
}

/* Diffing a tree against itself yields no operations. */
static void
test_diff_identical(void)
{
    struct cas *store = make_store("ident");
    struct cas_tree *ct = cas_tree_new(store);
    struct cas_layer *L = cas_layer_new(ct, 0);
    char root[CAS_HASH_HEX + 1];

    put_file(L, "a/b", "x", 0644);
    put_file(L, "c", "y", 0644);
    cas_layer_commit(L, root);
    cas_layer_free(L);

    int ops = 0;

    ASSERT_INT_EQ(cas_sync_diff(ct, root, root, count_cb, &ops), CAS_OK);
    ASSERT_INT_EQ(ops, 0);

    cas_tree_free(ct);
    cas_free(store);
}

/* Diffing from the empty tree enumerates all of the target as upserts;
 * applying them to an empty layer rebuilds it. */
static void
test_diff_from_empty(void)
{
    struct cas *store = make_store("fromempty");
    struct cas_tree *ct = cas_tree_new(store);
    struct cas_layer *L = cas_layer_new(ct, 0);
    char root[CAS_HASH_HEX + 1];

    put_file(L, "x/y/z", "deep", 0644);
    put_file(L, "top", "t", 0644);
    cas_layer_commit(L, root);
    cas_layer_free(L);

    struct cas_layer *L2 = cas_layer_new(ct, 0);
    char rebuilt[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_sync_apply(ct, "", root, L2), CAS_OK);
    ASSERT_INT_EQ(cas_layer_commit(L2, rebuilt), CAS_OK);
    cas_layer_free(L2);

    ASSERT_STR_EQ(rebuilt, root);

    cas_tree_free(ct);
    cas_free(store);
}

/****************************************************************
 * Missing objects
 ****************************************************************/

static void
test_missing(void)
{
    struct cas *store = make_store("missing");
    struct cas_tree *ct = cas_tree_new(store);

    struct cas_layer *la = cas_layer_new(ct, 0);
    char ra[CAS_HASH_HEX + 1];

    put_file(la, "shared/x", "1", 0644);
    cas_layer_commit(la, ra);
    cas_layer_free(la);

    struct cas_layer *lb = cas_layer_open(ct, ra, 0);
    char rb[CAS_HASH_HEX + 1];

    put_file(lb, "new/y", "2", 0644);            /* adds a subtree */
    cas_layer_commit(lb, rb);
    cas_layer_free(lb);

    struct hashvec reachA = { 0 }, reachB = { 0 }, miss = { 0 };

    ASSERT_INT_EQ(cas_sync_missing(ct, "", ra, hv_collect, &reachA), CAS_OK);
    ASSERT_INT_EQ(cas_sync_missing(ct, "", rb, hv_collect, &reachB), CAS_OK);
    ASSERT_INT_EQ(cas_sync_missing(ct, ra, rb, hv_collect, &miss), CAS_OK);

    /* exactly three objects are new: the root, the "new" dir, the "2"
     * blob; "shared" and its blob are shared and pruned. */
    ASSERT_INT_EQ((int)miss.n, 3);

    /* soundness: everything reported is in B. */
    for (size_t i = 0; i < miss.n; i++)
        ASSERT(hv_has(&reachB, miss.v[i]));
    /* minimality: nothing reported is already in A. */
    for (size_t i = 0; i < miss.n; i++)
        ASSERT(!hv_has(&reachA, miss.v[i]));
    /* completeness: all of B is covered by A plus the missing set. */
    for (size_t i = 0; i < reachB.n; i++)
        ASSERT(hv_has(&miss, reachB.v[i]) || hv_has(&reachA, reachB.v[i]));

    /* nothing is missing between a root and itself. */
    struct hashvec none = { 0 };

    ASSERT_INT_EQ(cas_sync_missing(ct, rb, rb, hv_collect, &none), CAS_OK);
    ASSERT_INT_EQ((int)none.n, 0);

    hv_free(&reachA);
    hv_free(&reachB);
    hv_free(&miss);
    hv_free(&none);
    cas_tree_free(ct);
    cas_free(store);
}

/****************************************************************
 * Missing objects as a pack
 ****************************************************************/

static void
read_eq(struct cas_tree *ct, const char *root, const char *path,
        const char *want)
{
    void *buf = NULL;
    size_t len = 0;

    ASSERT_INT_EQ(cas_tree_readfile(ct, root, path, &buf, &len), CAS_OK);
    ASSERT_INT_EQ((int)len, (int)strlen(want));
    ASSERT(len == 0 || memcmp(buf, want, len) == 0);
    free(buf);
}

/* A pack of the objects missing between two roots is complete whether the
 * store holds them loose or packed, and importing the full pack followed
 * by the delta pack into a fresh store reconstructs the new root. */
static void
test_pack_missing(void)
{
    struct cas *store = make_store("packsrc");
    struct cas_tree *ct = cas_tree_new(store);

    struct cas_layer *la = cas_layer_new(ct, 0);
    char ra[CAS_HASH_HEX + 1];

    put_file(la, "a/x", "1", 0644);
    put_file(la, "b/y", "2", 0644);
    cas_layer_commit(la, ra);
    cas_layer_free(la);

    struct cas_layer *lb = cas_layer_open(ct, ra, 0);
    char rb[CAS_HASH_HEX + 1];

    put_file(lb, "a/x", "changed", 0644);        /* modify under a */
    put_file(lb, "c/z", "new", 0644);            /* new subtree */
    cas_layer_commit(lb, rb);
    cas_layer_free(lb);

    char basepack[512], fullpack[512], delta[512];

    snprintf(basepack, sizeof basepack, "%s/base.pack", tmpdir);
    snprintf(fullpack, sizeof fullpack, "%s/full.pack", tmpdir);
    snprintf(delta, sizeof delta, "%s/delta.pack", tmpdir);

    /* The base pack carries all of A, the full pack all of B, and the
     * delta only what B adds over A.  Draw them from loose objects
     * (nothing is packed yet). */
    ASSERT_INT_EQ(cas_sync_pack_missing(ct, "", ra, basepack,
                                        CAS_COMPRESS_NEVER, CAS_CODEC_NONE),
                  CAS_OK);
    ASSERT_INT_EQ(cas_sync_pack_missing(ct, "", rb, fullpack,
                                        CAS_COMPRESS_NEVER, CAS_CODEC_NONE),
                  CAS_OK);
    ASSERT_INT_EQ(cas_sync_pack_missing(ct, ra, rb, delta,
                                        CAS_COMPRESS_NEVER, CAS_CODEC_NONE),
                  CAS_OK);

    struct cas_pack *pb = cas_pack_open(basepack);
    struct cas_pack *pf = cas_pack_open(fullpack);
    struct cas_pack *pd = cas_pack_open(delta);

    ASSERT(pb != NULL);
    ASSERT(pf != NULL);
    ASSERT(pd != NULL);
    ASSERT(cas_pack_count(pd) > 0);
    ASSERT(cas_pack_count(pd) < cas_pack_count(pf));

    int nb = cas_pack_count(pb), nd = cas_pack_count(pd);

    /* An empty delta (root against itself) writes no pack at all. */
    char nildelta[512];

    snprintf(nildelta, sizeof nildelta, "%s/nil.pack", tmpdir);
    ASSERT_INT_EQ(cas_sync_pack_missing(ct, rb, rb, nildelta,
                                        CAS_COMPRESS_NEVER, CAS_CODEC_NONE),
                  CAS_OK);
    ASSERT(cas_pack_open(nildelta) == NULL);

    /* Pack the whole store into its own pack and drop the loose copies, so
     * the only source left is the pack, then rebuild the delta.  It must
     * come out identical: the subset writer reads packed objects too. */
    char mainpack[512];
    uint64_t removed = 0;

    snprintf(mainpack, sizeof mainpack, "%s/pack.dat", cas_basedir(store));
    ASSERT_INT_EQ(cas_pack_create(store, mainpack), CAS_OK);
    ASSERT_INT_EQ(cas_reload_pack(store), CAS_OK);
    ASSERT_INT_EQ(cas_pack_reclaim(store, mainpack, &removed), CAS_OK);
    ASSERT(removed > 0);

    char delta2[512];

    snprintf(delta2, sizeof delta2, "%s/delta2.pack", tmpdir);
    ASSERT_INT_EQ(cas_sync_pack_missing(ct, ra, rb, delta2,
                                        CAS_COMPRESS_NEVER, CAS_CODEC_NONE),
                  CAS_OK);

    struct cas_pack *pd2 = cas_pack_open(delta2);

    ASSERT(pd2 != NULL);
    ASSERT_INT_EQ(cas_pack_count(pd2), nd);

    cas_pack_close(pd2);
    cas_pack_close(pd);

    /* End to end: seed a fresh store with the base pack (all of A), then
     * ship only the delta on top, and the new root B resolves there. */
    struct cas *dst = make_store("packdst");
    struct cas_tree *ct2 = cas_tree_new(dst);
    uint64_t total = 0, stored = 0;

    ASSERT_INT_EQ(cas_pack_import(pb, dst, CAS_COMPRESS_NEVER, CAS_CODEC_NONE,
                                  cas_tree_check_object, &total, &stored),
                  CAS_OK);
    ASSERT_INT_EQ((int)stored, nb);

    struct cas_pack *pd_r = cas_pack_open(delta);

    ASSERT(pd_r != NULL);
    ASSERT_INT_EQ(cas_pack_import(pd_r, dst, CAS_COMPRESS_NEVER,
                                  CAS_CODEC_NONE, cas_tree_check_object,
                                  &total, &stored),
                  CAS_OK);
    ASSERT_INT_EQ((int)stored, nd);      /* the delta is all new over A */
    cas_pack_close(pd_r);

    read_eq(ct2, rb, "a/x", "changed");
    read_eq(ct2, rb, "b/y", "2");
    read_eq(ct2, rb, "c/z", "new");

    cas_pack_close(pf);
    cas_pack_close(pb);
    cas_tree_free(ct2);
    cas_free(dst);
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

    fprintf(stderr, "--- cas-sync tests ---\n");
    RUN(test_diff_apply_roundtrip);
    RUN(test_diff_identical);
    RUN(test_diff_from_empty);
    RUN(test_missing);
    RUN(test_pack_missing);
    TEST_REPORT();
}

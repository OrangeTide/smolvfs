/* test_cas_layer.c : unit tests for the delta-merge layer */

#define _POSIX_C_SOURCE 200809L

#include "cas-layer.h"
#include "cas-tree.h"
#include "test.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TYPE_IS_REG(m) (((m) & CAS_TREE_S_IFMT) == CAS_TREE_S_IFREG ? 1 : 0)

static char tmpdir[] = "/tmp/test_cas_layer_XXXXXX";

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
 * Helpers
 ****************************************************************/

static int
put_file(struct cas_layer *L, const char *path, const char *data, int perm)
{
    struct cas_layer_ent e;

    memset(&e, 0, sizeof e);
    e.mode = CAS_TREE_S_IFREG | perm;
    e.data = data;
    e.datalen = strlen(data);
    return cas_layer_upsert(L, path, &e);
}

static int
put_dir(struct cas_layer *L, const char *path, int perm)
{
    struct cas_layer_ent e;

    memset(&e, 0, sizeof e);
    e.mode = CAS_TREE_S_IFDIR | perm;
    return cas_layer_upsert(L, path, &e);
}

static int
put_link(struct cas_layer *L, const char *path, const char *target)
{
    struct cas_layer_ent e;

    memset(&e, 0, sizeof e);
    e.mode = CAS_TREE_S_IFLNK | 0777;
    e.symlink = target;
    return cas_layer_upsert(L, path, &e);
}

/* Read a file from a committed tree and compare it to want. */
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

    return cas_tree_resolve(ct, root, path, 0, &loc) == CAS_OK;
}

/* Subtree hash at a path in a committed tree (empty string on failure). */
static void
subtree_hash(struct cas_tree *ct, const char *root, const char *path,
             char out[CAS_HASH_HEX + 1])
{
    struct cas_tree_loc loc;

    if (cas_tree_resolve(ct, root, path, 0, &loc) == CAS_OK)
        memcpy(out, loc.hash, CAS_HASH_HEX + 1);
    else
        out[0] = '\0';
}

/****************************************************************
 * Tests
 ****************************************************************/

/* An explicitly created empty directory must commit to a real, loadable
 * subtree object, not an empty hash that corrupts its parent tree. */
static void
test_empty_dir(void)
{
    struct cas *store = make_store("emptydir");
    struct cas_tree *ct = cas_tree_new(store);
    struct cas_layer *L = cas_layer_new(ct, 0);
    char root[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(put_dir(L, "dev", 0755), CAS_OK);      /* top-level empty */
    ASSERT_INT_EQ(put_dir(L, "a/b", 0755), CAS_OK);      /* nested empty */
    ASSERT_INT_EQ(put_file(L, "f", "x", 0644), CAS_OK);  /* a sibling leaf */
    ASSERT_INT_EQ(cas_layer_commit(L, root), CAS_OK);
    cas_layer_free(L);

    /* The root and both empty directories must load, and each empty
     * directory resolves to a real subtree object with zero entries. */
    struct cas_tree_dir d;

    ASSERT_INT_EQ(cas_tree_load(ct, root, &d), CAS_OK);
    cas_tree_dir_free(&d);

    ASSERT(exists(ct, root, "dev"));
    ASSERT(exists(ct, root, "a/b"));
    ASSERT(read_eq(ct, root, "f", "x"));

    char h[CAS_HASH_HEX + 1];

    subtree_hash(ct, root, "dev", h);
    ASSERT(h[0] != '\0');
    ASSERT_INT_EQ(cas_tree_load(ct, h, &d), CAS_OK);
    ASSERT_INT_EQ(d.count, 0);
    cas_tree_dir_free(&d);

    cas_tree_free(ct);
    cas_free(store);
}

static void
test_build_and_read(void)
{
    struct cas *store = make_store("build");
    struct cas_tree *ct = cas_tree_new(store);
    struct cas_layer *L = cas_layer_new(ct, 0);

    ASSERT(L != NULL);
    ASSERT_INT_EQ(put_file(L, "etc/motd", "hello\n", 0644), CAS_OK);
    ASSERT_INT_EQ(put_file(L, "etc/hosts", "127.0.0.1\n", 0644), CAS_OK);
    ASSERT_INT_EQ(put_file(L, "bin/sh", "#!\n", 0755), CAS_OK);

    char root[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_layer_commit(L, root), CAS_OK);
    ASSERT_INT_EQ((int)strlen(root), CAS_HASH_HEX);

    ASSERT(read_eq(ct, root, "etc/motd", "hello\n"));
    ASSERT(read_eq(ct, root, "etc/hosts", "127.0.0.1\n"));
    ASSERT(read_eq(ct, root, "bin/sh", "#!\n"));
    ASSERT(exists(ct, root, "etc"));
    ASSERT(!exists(ct, root, "nope"));

    cas_layer_free(L);
    cas_tree_free(ct);
    cas_free(store);
}

static void
test_empty_is_deterministic(void)
{
    struct cas *store = make_store("empty");
    struct cas_tree *ct = cas_tree_new(store);

    /* An empty layer commits the same root as an empty cas_tree_dir. */
    struct cas_tree_dir d;

    cas_tree_dir_init(&d);

    char direct[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_tree_store(ct, &d, direct), CAS_OK);
    cas_tree_dir_free(&d);

    struct cas_layer *L = cas_layer_new(ct, 0);
    char root[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_layer_commit(L, root), CAS_OK);
    ASSERT_STR_EQ(root, direct);

    cas_layer_free(L);
    cas_tree_free(ct);
    cas_free(store);
}

static void
test_cow_sharing(void)
{
    struct cas *store = make_store("cow");
    struct cas_tree *ct = cas_tree_new(store);

    struct cas_layer *L = cas_layer_new(ct, 0);
    char root0[CAS_HASH_HEX + 1];

    put_file(L, "a/x", "1", 0644);
    put_file(L, "b/y", "2", 0644);
    ASSERT_INT_EQ(cas_layer_commit(L, root0), CAS_OK);
    cas_layer_free(L);

    char b0[CAS_HASH_HEX + 1], a0[CAS_HASH_HEX + 1];

    subtree_hash(ct, root0, "b", b0);
    subtree_hash(ct, root0, "a", a0);

    /* Change one file under a; b must be untouched and shared by hash. */
    struct cas_layer *L2 = cas_layer_open(ct, root0, 0);
    char root1[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(put_file(L2, "a/x", "changed", 0644), CAS_OK);
    ASSERT_INT_EQ(cas_layer_commit(L2, root1), CAS_OK);
    cas_layer_free(L2);

    ASSERT(strcmp(root0, root1) != 0);
    ASSERT(read_eq(ct, root1, "a/x", "changed"));
    ASSERT(read_eq(ct, root1, "b/y", "2"));

    char b1[CAS_HASH_HEX + 1], a1[CAS_HASH_HEX + 1];

    subtree_hash(ct, root1, "b", b1);
    subtree_hash(ct, root1, "a", a1);
    ASSERT_STR_EQ(b1, b0);               /* unchanged subtree shared */
    ASSERT(strcmp(a1, a0) != 0);         /* changed subtree rewritten */

    cas_tree_free(ct);
    cas_free(store);
}

static void
test_delete(void)
{
    struct cas *store = make_store("del");
    struct cas_tree *ct = cas_tree_new(store);

    struct cas_layer *L = cas_layer_new(ct, 0);
    char root0[CAS_HASH_HEX + 1];

    put_file(L, "d/f1", "a", 0644);
    put_file(L, "d/f2", "b", 0644);
    cas_layer_commit(L, root0);
    cas_layer_free(L);

    struct cas_layer *L2 = cas_layer_open(ct, root0, 0);
    char root1[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_layer_delete(L2, "d/f1"), CAS_OK);
    cas_layer_commit(L2, root1);
    cas_layer_free(L2);

    ASSERT(!exists(ct, root1, "d/f1"));
    ASSERT(read_eq(ct, root1, "d/f2", "b"));

    /* Deleting an absent path is a no-op: the root is unchanged. */
    struct cas_layer *L3 = cas_layer_open(ct, root1, 0);
    char root2[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_layer_delete(L3, "d/none"), CAS_OK);
    ASSERT_INT_EQ(cas_layer_delete(L3, "gone/entirely"), CAS_OK);
    cas_layer_commit(L3, root2);
    cas_layer_free(L3);
    ASSERT_STR_EQ(root2, root1);

    cas_tree_free(ct);
    cas_free(store);
}

static void
test_opaque(void)
{
    struct cas *store = make_store("opaque");
    struct cas_tree *ct = cas_tree_new(store);

    struct cas_layer *L = cas_layer_new(ct, 0);
    char root0[CAS_HASH_HEX + 1];

    put_file(L, "o/keep", "k", 0644);
    put_file(L, "o/old", "x", 0644);
    cas_layer_commit(L, root0);
    cas_layer_free(L);

    struct cas_layer *L2 = cas_layer_open(ct, root0, 0);
    char root1[CAS_HASH_HEX + 1];

    cas_layer_begin(L2);                 /* a new layer */
    ASSERT_INT_EQ(put_file(L2, "o/new", "n", 0644), CAS_OK);
    ASSERT_INT_EQ(cas_layer_opaque(L2, "o"), CAS_OK);
    cas_layer_commit(L2, root1);
    cas_layer_free(L2);

    ASSERT(read_eq(ct, root1, "o/new", "n"));   /* current layer kept */
    ASSERT(!exists(ct, root1, "o/keep"));        /* inherited dropped */
    ASSERT(!exists(ct, root1, "o/old"));

    cas_tree_free(ct);
    cas_free(store);
}

/* Upserting a directory over an existing one updates its metadata and
 * keeps its children; its object (and hash) are unchanged. */
static void
test_dir_metadata_merge(void)
{
    struct cas *store = make_store("dmeta");
    struct cas_tree *ct = cas_tree_new(store);

    struct cas_layer *L = cas_layer_new(ct, 0);
    char root0[CAS_HASH_HEX + 1];

    put_dir(L, "d", 0755);
    put_file(L, "d/f", "body", 0644);
    cas_layer_commit(L, root0);
    cas_layer_free(L);

    char dsub0[CAS_HASH_HEX + 1];
    struct cas_tree_loc loc;

    ASSERT_INT_EQ(cas_tree_resolve(ct, root0, "d", 0, &loc), CAS_OK);
    memcpy(dsub0, loc.hash, sizeof dsub0);

    struct cas_layer *L2 = cas_layer_open(ct, root0, 0);
    char root1[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(put_dir(L2, "d", 0700), CAS_OK);   /* metadata only */
    cas_layer_commit(L2, root1);
    cas_layer_free(L2);

    /* The child survives, and d's subtree object is untouched. */
    ASSERT(read_eq(ct, root1, "d/f", "body"));
    ASSERT_INT_EQ(cas_tree_resolve(ct, root1, "d", 0, &loc), CAS_OK);
    ASSERT_INT_EQ(loc.mode & 0777, 0700);
    ASSERT_STR_EQ(loc.hash, dsub0);                  /* same object */

    cas_tree_free(ct);
    cas_free(store);
}

static void
test_symlink_follow(void)
{
    struct cas *store = make_store("follow");
    struct cas_tree *ct = cas_tree_new(store);

    /* With following on, a symlink in the path redirects a later write. */
    struct cas_layer *L = cas_layer_new(ct, CAS_LAYER_FOLLOW_SYMLINKS);
    char root[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(put_dir(L, "real", 0755), CAS_OK);
    ASSERT_INT_EQ(put_link(L, "link", "real"), CAS_OK);
    ASSERT_INT_EQ(put_file(L, "link/f", "y", 0644), CAS_OK);
    cas_layer_commit(L, root);
    cas_layer_free(L);

    ASSERT(read_eq(ct, root, "real/f", "y"));

    /* With following off, the symlink is a literal non-directory, so a
     * write through it is an error. */
    struct cas_layer *L2 = cas_layer_new(ct, 0);

    ASSERT_INT_EQ(put_dir(L2, "real", 0755), CAS_OK);
    ASSERT_INT_EQ(put_link(L2, "link", "real"), CAS_OK);
    ASSERT_INT_EQ(put_file(L2, "link/f", "y", 0644), CAS_ERR);
    cas_layer_free(L2);

    cas_tree_free(ct);
    cas_free(store);
}

static void
test_stat_hardlink(void)
{
    struct cas *store = make_store("stat");
    struct cas_tree *ct = cas_tree_new(store);
    struct cas_layer *L = cas_layer_new(ct, 0);

    ASSERT_INT_EQ(put_file(L, "f", "content", 0644), CAS_OK);

    struct cas_layer_ent st;

    ASSERT_INT_EQ(cas_layer_stat(L, "f", &st), CAS_OK);
    ASSERT_INT_EQ(TYPE_IS_REG(st.mode), 1);

    /* Make g a hard link to f: same blob, same mode. */
    struct cas_layer_ent link;

    memset(&link, 0, sizeof link);
    link.mode = st.mode;
    link.blob = st.blob;                 /* used immediately, before mutation */
    ASSERT_INT_EQ(cas_layer_upsert(L, "g", &link), CAS_OK);

    char root[CAS_HASH_HEX + 1];

    cas_layer_commit(L, root);

    ASSERT(read_eq(ct, root, "f", "content"));
    ASSERT(read_eq(ct, root, "g", "content"));

    char hf[CAS_HASH_HEX + 1], hg[CAS_HASH_HEX + 1];

    subtree_hash(ct, root, "f", hf);
    subtree_hash(ct, root, "g", hg);
    ASSERT_STR_EQ(hf, hg);               /* one blob, two names */

    ASSERT_INT_EQ(cas_layer_stat(L, "absent", &st), CAS_ENOTFOUND);

    cas_layer_free(L);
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

    fprintf(stderr, "--- cas-layer tests ---\n");
    RUN(test_build_and_read);
    RUN(test_empty_dir);
    RUN(test_empty_is_deterministic);
    RUN(test_cow_sharing);
    RUN(test_delete);
    RUN(test_opaque);
    RUN(test_dir_metadata_merge);
    RUN(test_symlink_follow);
    RUN(test_stat_hardlink);
    TEST_REPORT();
}

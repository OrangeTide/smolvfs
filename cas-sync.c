/* cas-sync.c : diff two tree roots and find the objects a peer lacks */
/* Copyright (c) 2026 Jon Mayo <jon@rm-f.net>
 * Licensed under BSD-2-Clause-Patent OR MIT */

#include "cas-sync.h"
#include "cas-pack.h"
#include "cas.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TYPE(m) ((m) & CAS_TREE_S_IFMT)
#define SYNC_MAX_DEPTH 1024

/****************************************************************
 * A set of content hashes
 ****************************************************************/

struct hset {
    char (*keys)[CAS_HASH_HEX + 1];
    unsigned char *used;
    size_t cap, n;
};

static unsigned long
hstr(const char *s)
{
    unsigned long h = 5381;

    for (; *s; s++)
        h = ((h << 5) + h) ^ (unsigned char)*s;
    return h;
}

static int
hset_init(struct hset *hs, size_t cap)
{
    hs->cap = cap;
    hs->n = 0;
    hs->keys = calloc(cap, sizeof *hs->keys);
    hs->used = calloc(cap, 1);
    if (!hs->keys || !hs->used) {
        free(hs->keys);
        free(hs->used);
        hs->keys = NULL;
        hs->used = NULL;
        return CAS_ENOMEM;
    }
    return CAS_OK;
}

static void
hset_free(struct hset *hs)
{
    free(hs->keys);
    free(hs->used);
    hs->keys = NULL;
    hs->used = NULL;
}

static int
hset_contains(const struct hset *hs, const char *key)
{
    size_t i = hstr(key) & (hs->cap - 1);

    while (hs->used[i]) {
        if (strcmp(hs->keys[i], key) == 0)
            return 1;
        i = (i + 1) & (hs->cap - 1);
    }
    return 0;
}

static int hset_add(struct hset *hs, const char *key);

static int
hset_grow(struct hset *hs)
{
    struct hset bigger;

    if (hset_init(&bigger, hs->cap * 2) != CAS_OK)
        return CAS_ENOMEM;
    for (size_t i = 0; i < hs->cap; i++)
        if (hs->used[i] && hset_add(&bigger, hs->keys[i]) < 0) {
            hset_free(&bigger);
            return CAS_ENOMEM;
        }
    hset_free(hs);
    *hs = bigger;
    return CAS_OK;
}

/* Returns 1 if added, 0 if already present, -1 on OOM. */
static int
hset_add(struct hset *hs, const char *key)
{
    if ((hs->n + 1) * 4 >= hs->cap * 3 && hset_grow(hs) != CAS_OK)
        return -1;

    size_t i = hstr(key) & (hs->cap - 1);

    while (hs->used[i]) {
        if (strcmp(hs->keys[i], key) == 0)
            return 0;
        i = (i + 1) & (hs->cap - 1);
    }
    snprintf(hs->keys[i], CAS_HASH_HEX + 1, "%s", key);
    hs->used[i] = 1;
    hs->n++;
    return 1;
}

/****************************************************************
 * Diff
 ****************************************************************/

static char *
pjoin(const char *dir, const char *name)
{
    if (!dir[0])
        return strdup(name);

    size_t dl = strlen(dir), nl = strlen(name);
    char *p = malloc(dl + 1 + nl + 1);

    if (p) {
        memcpy(p, dir, dl);
        p[dl] = '/';
        memcpy(p + dl + 1, name, nl + 1);
    }
    return p;
}

static int
meta_eq(const struct cas_tree_entry *a, const struct cas_tree_entry *b)
{
    return a->mode == b->mode && a->uid == b->uid && a->gid == b->gid &&
           a->mtime_s == b->mtime_s && a->mtime_ns == b->mtime_ns;
}

static int
load_or_empty(struct cas_tree *ct, const char *hash, struct cas_tree_dir *d)
{
    if (hash && hash[0])
        return cas_tree_load(ct, hash, d);
    cas_tree_dir_init(d);
    return CAS_OK;
}

static int
diff_dir(struct cas_tree *ct, const char *ahash, const char *bhash,
         const char *path, cas_sync_diff_fn fn, void *ctx, int depth);

static int
emit_add(struct cas_tree *ct, const char *path,
         const struct cas_tree_entry *be, cas_sync_diff_fn fn, void *ctx,
         int depth)
{
    char *child = pjoin(path, be->name);

    if (!child)
        return CAS_ENOMEM;

    int rc = fn(CAS_SYNC_UPSERT, child, be, ctx);

    if (rc == CAS_OK && TYPE(be->mode) == CAS_TREE_S_IFDIR)
        rc = diff_dir(ct, "", be->hash, child, fn, ctx, depth + 1);
    free(child);
    return rc;
}

static int
emit_same(struct cas_tree *ct, const char *path,
          const struct cas_tree_entry *ae, const struct cas_tree_entry *be,
          cas_sync_diff_fn fn, void *ctx, int depth)
{
    if (strcmp(ae->hash, be->hash) == 0 && meta_eq(ae, be))
        return CAS_OK;                  /* identical: prune */

    char *child = pjoin(path, be->name);

    if (!child)
        return CAS_ENOMEM;

    int adir = TYPE(ae->mode) == CAS_TREE_S_IFDIR;
    int bdir = TYPE(be->mode) == CAS_TREE_S_IFDIR;
    int rc = CAS_OK;

    if (adir && bdir) {
        if (!meta_eq(ae, be))
            rc = fn(CAS_SYNC_UPSERT, child, be, ctx);
        if (rc == CAS_OK && strcmp(ae->hash, be->hash) != 0)
            rc = diff_dir(ct, ae->hash, be->hash, child, fn, ctx, depth + 1);
    } else {
        rc = fn(CAS_SYNC_UPSERT, child, be, ctx);
        if (rc == CAS_OK && bdir)
            rc = diff_dir(ct, "", be->hash, child, fn, ctx, depth + 1);
    }
    free(child);
    return rc;
}

static int
diff_dir(struct cas_tree *ct, const char *ahash, const char *bhash,
         const char *path, cas_sync_diff_fn fn, void *ctx, int depth)
{
    if (depth > SYNC_MAX_DEPTH)
        return CAS_ERR;

    struct cas_tree_dir a, b;
    int rc = load_or_empty(ct, ahash, &a);

    if (rc != CAS_OK)
        return rc;
    rc = load_or_empty(ct, bhash, &b);
    if (rc != CAS_OK) {
        cas_tree_dir_free(&a);
        return rc;
    }

    int i = 0, j = 0;

    while (rc == CAS_OK && (i < a.count || j < b.count)) {
        if (j >= b.count) {
            char *child = pjoin(path, a.entries[i].name);

            rc = child ? fn(CAS_SYNC_DELETE, child, NULL, ctx) : CAS_ENOMEM;
            free(child);
            i++;
        } else if (i >= a.count) {
            rc = emit_add(ct, path, &b.entries[j], fn, ctx, depth);
            j++;
        } else {
            int c = strcmp(a.entries[i].name, b.entries[j].name);

            if (c < 0) {
                char *child = pjoin(path, a.entries[i].name);

                rc = child ? fn(CAS_SYNC_DELETE, child, NULL, ctx)
                           : CAS_ENOMEM;
                free(child);
                i++;
            } else if (c > 0) {
                rc = emit_add(ct, path, &b.entries[j], fn, ctx, depth);
                j++;
            } else {
                rc = emit_same(ct, path, &a.entries[i], &b.entries[j],
                               fn, ctx, depth);
                i++;
                j++;
            }
        }
    }

    cas_tree_dir_free(&a);
    cas_tree_dir_free(&b);
    return rc;
}

int
cas_sync_diff(struct cas_tree *ct, const char *base_root,
              const char *new_root, cas_sync_diff_fn fn, void *ctx)
{
    if (base_root && new_root && base_root[0] && new_root[0] &&
        strcmp(base_root, new_root) == 0)
        return CAS_OK;                  /* same tree: no change */
    return diff_dir(ct, base_root, new_root, "", fn, ctx, 0);
}

/****************************************************************
 * Apply a diff into a layer
 ****************************************************************/

static int
apply_cb(enum cas_sync_op op, const char *path,
         const struct cas_tree_entry *e, void *ctx)
{
    struct cas_layer *L = ctx;

    if (op == CAS_SYNC_DELETE)
        return cas_layer_delete(L, path);

    struct cas_layer_ent ent;

    memset(&ent, 0, sizeof ent);
    ent.mode = e->mode;
    ent.uid = e->uid;
    ent.gid = e->gid;
    ent.mtime_s = e->mtime_s;
    ent.mtime_ns = e->mtime_ns;
    if (TYPE(e->mode) != CAS_TREE_S_IFDIR)
        ent.blob = e->hash;
    return cas_layer_upsert(L, path, &ent);
}

int
cas_sync_apply(struct cas_tree *ct, const char *base_root,
               const char *new_root, struct cas_layer *L)
{
    return cas_sync_diff(ct, base_root, new_root, apply_cb, L);
}

/****************************************************************
 * Missing objects
 ****************************************************************/

/* Add every object reachable from hash to H. */
static int
collect(struct cas_tree *ct, const char *hash, int is_tree, struct hset *H,
        int depth)
{
    if (depth > SYNC_MAX_DEPTH)
        return CAS_ERR;

    int r = hset_add(H, hash);

    if (r < 0)
        return CAS_ENOMEM;
    if (r == 0 || !is_tree)
        return CAS_OK;                  /* already seen, or a leaf blob */

    struct cas_tree_dir d;
    int rc = cas_tree_load(ct, hash, &d);

    if (rc != CAS_OK)
        return rc;
    for (int i = 0; i < d.count && rc == CAS_OK; i++)
        rc = collect(ct, d.entries[i].hash,
                     TYPE(d.entries[i].mode) == CAS_TREE_S_IFDIR, H,
                     depth + 1);
    cas_tree_dir_free(&d);
    return rc;
}

/* Report every object reachable from hash that is not in H. */
static int
walk_missing(struct cas_tree *ct, const char *hash, int is_tree,
             const struct hset *H, struct hset *M, cas_sync_missing_fn fn,
             void *ctx, int depth)
{
    if (depth > SYNC_MAX_DEPTH)
        return CAS_ERR;
    if (hset_contains(H, hash))
        return CAS_OK;                  /* peer has it; prune the subtree */

    int r = hset_add(M, hash);

    if (r < 0)
        return CAS_ENOMEM;
    if (r == 0)
        return CAS_OK;                  /* already reported */

    int rc = fn(hash, ctx);

    if (rc != CAS_OK || !is_tree)
        return rc;

    struct cas_tree_dir d;

    rc = cas_tree_load(ct, hash, &d);
    if (rc != CAS_OK)
        return rc;
    for (int i = 0; i < d.count && rc == CAS_OK; i++)
        rc = walk_missing(ct, d.entries[i].hash,
                          TYPE(d.entries[i].mode) == CAS_TREE_S_IFDIR, H, M,
                          fn, ctx, depth + 1);
    cas_tree_dir_free(&d);
    return rc;
}

int
cas_sync_missing(struct cas_tree *ct, const char *have_root,
                 const char *want_root, cas_sync_missing_fn fn, void *ctx)
{
    if (!want_root || !want_root[0])
        return CAS_OK;

    struct hset H, M;
    int rc = hset_init(&H, 256);

    if (rc != CAS_OK)
        return rc;
    rc = hset_init(&M, 256);
    if (rc != CAS_OK) {
        hset_free(&H);
        return rc;
    }

    if (have_root && have_root[0])
        rc = collect(ct, have_root, 1, &H, 0);
    if (rc == CAS_OK)
        rc = walk_missing(ct, want_root, 1, &H, &M, fn, ctx, 0);

    hset_free(&H);
    hset_free(&M);
    return rc;
}

/****************************************************************
 * Missing objects as a pack
 ****************************************************************/

static int
collect_into_set(const char *hash, void *ctx)
{
    return hset_add(ctx, hash) < 0 ? CAS_ENOMEM : CAS_OK;
}

static int
keep_in_set(const char *hash, void *ctx)
{
    return hset_contains(ctx, hash);
}

int
cas_sync_pack_missing(struct cas_tree *ct, const char *have_root,
                      const char *want_root, const char *path, int policy,
                      int codec)
{
    struct hset m;
    int rc = hset_init(&m, 256);

    if (rc != CAS_OK)
        return rc;

    rc = cas_sync_missing(ct, have_root, want_root, collect_into_set, &m);
    if (rc == CAS_OK)
        rc = cas_pack_create_subset(cas_tree_cas(ct), path, policy, codec,
                                    keep_in_set, &m);
    hset_free(&m);
    return rc;
}

/* cas-layer.c : fold filesystem deltas into a cas-tree root */
/* Copyright (c) 2026 Jon Mayo <jon@rm-f.net>
 * Licensed under BSD-2-Clause-Patent OR MIT */

#include "cas-layer.h"
#include "cas.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULT_MAX_ENTRIES ((uint64_t)8 << 20)
#define DEFAULT_MAX_DEPTH   1024
#define LINK_MAX_CHASE      40
#define LAYER_BASE          (-1L)

#define TYPE(m) ((m) & CAS_TREE_S_IFMT)

struct lnode {
    char *name;
    int mode;
    int uid, gid;
    int64_t mtime_s;
    int32_t mtime_ns;
    char hash[CAS_HASH_HEX + 1];    /* leaf blob, or dir subtree when clean */
    struct lnode *parent;
    struct lnode **ch;
    size_t nch, cap;
    long layer;
    unsigned loaded : 1;            /* dir: children faulted in */
    unsigned dirty : 1;             /* dir: changed since the base */
};

struct cas_layer {
    struct cas_tree *ct;
    struct cas *store;
    int flags;
    struct lnode *root;
    long cur_layer;
    uint64_t nentries;              /* nodes this layer has created */
    uint64_t max_entries;
    unsigned max_depth;
};

/****************************************************************
 * Nodes
 ****************************************************************/

static struct lnode *
node_new(const char *name, int mode, long layer)
{
    struct lnode *n = calloc(1, sizeof *n);

    if (!n)
        return NULL;
    n->name = name ? strdup(name) : strdup("");
    if (!n->name) {
        free(n);
        return NULL;
    }
    n->mode = mode;
    n->layer = layer;
    return n;
}

static void
node_free(struct lnode *n)
{
    if (!n)
        return;
    for (size_t i = 0; i < n->nch; i++)
        node_free(n->ch[i]);
    free(n->ch);
    free(n->name);
    free(n);
}

static int
node_attach(struct lnode *parent, struct lnode *child)
{
    if (parent->nch == parent->cap) {
        size_t cap = parent->cap ? parent->cap * 2 : 8;
        struct lnode **ch = realloc(parent->ch, cap * sizeof *ch);

        if (!ch)
            return -1;
        parent->ch = ch;
        parent->cap = cap;
    }
    child->parent = parent;
    parent->ch[parent->nch++] = child;
    return 0;
}

static struct lnode *
find_child(struct lnode *parent, const char *name)
{
    for (size_t i = 0; i < parent->nch; i++)
        if (strcmp(parent->ch[i]->name, name) == 0)
            return parent->ch[i];
    return NULL;
}

static void
remove_child(struct lnode *parent, const char *name)
{
    for (size_t i = 0; i < parent->nch; i++)
        if (strcmp(parent->ch[i]->name, name) == 0) {
            node_free(parent->ch[i]);
            memmove(&parent->ch[i], &parent->ch[i + 1],
                    (parent->nch - i - 1) * sizeof *parent->ch);
            parent->nch--;
            return;
        }
}

/* Propagate the dirty mark from a changed directory up to the root. */
static void
mark_dirty(struct lnode *n)
{
    while (n && !n->dirty) {
        n->dirty = 1;
        n = n->parent;
    }
}

/* Fault a directory's children in from CAS on first access. */
static int
ensure_loaded(struct cas_layer *L, struct lnode *dir)
{
    if (TYPE(dir->mode) != CAS_TREE_S_IFDIR || dir->loaded)
        return CAS_OK;
    if (dir->hash[0] == '\0') {         /* a freshly created directory */
        dir->loaded = 1;
        return CAS_OK;
    }

    struct cas_tree_dir d;
    int rc = cas_tree_load(L->ct, dir->hash, &d);

    if (rc != CAS_OK)
        return rc;

    for (int i = 0; i < d.count; i++) {
        struct cas_tree_entry *e = &d.entries[i];
        struct lnode *c = node_new(e->name, e->mode, LAYER_BASE);

        if (!c) {
            cas_tree_dir_free(&d);
            return CAS_ENOMEM;
        }
        c->uid = e->uid;
        c->gid = e->gid;
        c->mtime_s = e->mtime_s;
        c->mtime_ns = e->mtime_ns;
        memcpy(c->hash, e->hash, sizeof c->hash);
        c->loaded = TYPE(e->mode) != CAS_TREE_S_IFDIR;  /* leaves need none */
        if (node_attach(dir, c) != 0) {
            node_free(c);
            cas_tree_dir_free(&d);
            return CAS_ENOMEM;
        }
    }
    cas_tree_dir_free(&d);
    dir->loaded = 1;
    return CAS_OK;
}

/****************************************************************
 * Path helpers
 ****************************************************************/

/* Split a slash path into components.  Returns a NULL-terminated array
 * (caller frees with free_parts) and sets *n, or NULL on OOM. */
static char **
split_path(const char *path, size_t *n)
{
    size_t cap = 8, cnt = 0;
    char **v = malloc(cap * sizeof *v);     /* non-NULL even for zero parts */
    const char *p = path;

    if (!v) {
        *n = 0;
        return NULL;
    }
    while (*p) {
        while (*p == '/')
            p++;
        if (!*p)
            break;

        const char *s = p;

        while (*p && *p != '/')
            p++;
        if (cnt == cap) {
            size_t nc = cap ? cap * 2 : 8;
            char **nv = realloc(v, nc * sizeof *nv);

            if (!nv)
                goto oom;
            v = nv;
            cap = nc;
        }
        v[cnt] = malloc((size_t)(p - s) + 1);
        if (!v[cnt])
            goto oom;
        memcpy(v[cnt], s, (size_t)(p - s));
        v[cnt][p - s] = '\0';
        cnt++;
    }
    *n = cnt;
    return v;
oom:
    for (size_t i = 0; i < cnt; i++)
        free(v[i]);
    free(v);
    return NULL;
}

static void
free_parts(char **v, size_t n)
{
    for (size_t i = 0; i < n; i++)
        free(v[i]);
    free(v);
}

/* Build a path from components i-exclusive prefix, a symlink target, and
 * the remaining components, then clamp ".." at the root as a chroot
 * would.  Returns a malloc'd string, or NULL on OOM. */
static char *
splice_target(char **comps, size_t n, size_t at, const char *target)
{
    size_t len = strlen(target) + 2;

    for (size_t i = 0; i < n; i++)
        if (i != at)
            len += strlen(comps[i]) + 1;

    char *raw = malloc(len + 1);

    if (!raw)
        return NULL;
    raw[0] = '\0';

    size_t w = 0;

    for (size_t i = 0; i < at; i++)
        w += (size_t)sprintf(raw + w, "%s/", comps[i]);
    w += (size_t)sprintf(raw + w, "%s", target);
    for (size_t i = at + 1; i < n; i++)
        w += (size_t)sprintf(raw + w, "/%s", comps[i]);

    /* Normalize: absolute target restarts at root (leading slash dropped
     * by split), ".." pops and is clamped there. */
    size_t m = 0;
    char **parts = split_path(raw, &m);

    free(raw);
    if (!parts)
        return NULL;

    char **out = malloc((m + 1) * sizeof *out);
    size_t ocnt = 0;
    size_t total = 1;

    if (!out) {
        free_parts(parts, m);
        return NULL;
    }
    for (size_t i = 0; i < m; i++) {
        if (strcmp(parts[i], ".") == 0)
            continue;
        if (strcmp(parts[i], "..") == 0) {
            if (ocnt)
                ocnt--;
            continue;
        }
        out[ocnt++] = parts[i];
    }
    for (size_t i = 0; i < ocnt; i++)
        total += strlen(out[i]) + 1;

    char *res = malloc(total);

    if (res) {
        size_t w2 = 0;

        for (size_t i = 0; i < ocnt; i++)
            w2 += (size_t)sprintf(res + w2, i ? "/%s" : "%s", out[i]);
        res[w2] = '\0';
    }
    free(out);
    free_parts(parts, m);
    return res;
}

/* Read a symlink target blob as a NUL-free string. */
static char *
read_link_target(struct cas_layer *L, const char *hash)
{
    struct cas_file cf;

    if (cas_open(L->store, &cf, hash) != CAS_OK)
        return NULL;

    char *s = NULL;

    if (!memchr(cf.data, '\0', cf.len)) {
        s = malloc(cf.len + 1);
        if (s) {
            memcpy(s, cf.data, cf.len);
            s[cf.len] = '\0';
        }
    }
    cas_close(&cf);
    return s;
}

/****************************************************************
 * Resolution
 ****************************************************************/

/* Resolve path to a node.  Follows symlinks only with the follow flag
 * set: intermediate components always, the final one when follow_final.
 * Creates missing directory components when create.  Sets *out to the
 * node, or NULL when a component is missing and create is off.  Returns
 * CAS_OK, or a CAS error (including CAS_ERR for not-a-directory, a
 * symlink loop, or a depth breach). */
static int
resolve(struct cas_layer *L, const char *path, int follow_final,
        int create, struct lnode **out)
{
    int follow = (L->flags & CAS_LAYER_FOLLOW_SYMLINKS) != 0;
    int links = 0;
    char *cur = strdup(path ? path : "");

    *out = NULL;
    if (!cur)
        return CAS_ENOMEM;

    for (;;) {
        size_t n = 0;
        char **comps = split_path(cur, &n);
        int rc = CAS_OK, restart = 0;
        struct lnode *node = L->root;

        if (!comps) {
            free(cur);
            return CAS_ENOMEM;
        }
        if (n > L->max_depth) {
            free_parts(comps, n);
            free(cur);
            return CAS_ERR;
        }
        if (n == 0) {                   /* the root itself */
            *out = node;
            free_parts(comps, n);
            free(cur);
            return CAS_OK;
        }

        for (size_t i = 0; i < n; i++) {
            int last = (i + 1 == n);

            rc = ensure_loaded(L, node);
            if (rc != CAS_OK)
                break;

            struct lnode *child = find_child(node, comps[i]);

            if (!child) {
                if (!create) {
                    *out = NULL;        /* not found; not an error */
                    break;
                }
                if (L->nentries >= L->max_entries) {
                    rc = CAS_ERR;
                    break;
                }
                child = node_new(comps[i], CAS_TREE_S_IFDIR | 0755,
                                 L->cur_layer);
                if (!child || node_attach(node, child) != 0) {
                    node_free(child);
                    rc = CAS_ENOMEM;
                    break;
                }
                child->loaded = 1;
                L->nentries++;
                mark_dirty(child);
                node = child;
                if (last)
                    *out = child;
                continue;
            }

            if (follow && TYPE(child->mode) == CAS_TREE_S_IFLNK &&
                (!last || follow_final)) {
                char *target = read_link_target(L, child->hash);

                if (!target || ++links > LINK_MAX_CHASE) {
                    free(target);
                    rc = CAS_ERR;
                    break;
                }

                char *norm = splice_target(comps, n, i, target);

                free(target);
                if (!norm) {
                    rc = CAS_ENOMEM;
                    break;
                }
                free(cur);
                cur = norm;
                restart = 1;
                break;
            }

            if (last) {
                *out = child;
                break;
            }
            if (TYPE(child->mode) != CAS_TREE_S_IFDIR) {
                rc = CAS_ERR;           /* a non-directory mid-path */
                break;
            }
            node = child;
        }

        free_parts(comps, n);
        if (rc != CAS_OK) {
            free(cur);
            *out = NULL;
            return rc;
        }
        if (!restart) {
            free(cur);
            return CAS_OK;
        }
        if (n > L->max_depth) {         /* re-checked next pass anyway */
            free(cur);
            return CAS_ERR;
        }
    }
}

/* Split a path into its parent directory and final component. */
static int
dir_and_base(const char *path, char **dir_out, const char **base_out)
{
    const char *slash = strrchr(path, '/');

    if (!slash) {
        *dir_out = strdup("");
        *base_out = path;
    } else {
        *dir_out = malloc((size_t)(slash - path) + 1);
        if (*dir_out) {
            memcpy(*dir_out, path, (size_t)(slash - path));
            (*dir_out)[slash - path] = '\0';
        }
        *base_out = slash + 1;
    }
    return *dir_out ? 0 : -1;
}

/****************************************************************
 * Lifecycle
 ****************************************************************/

static struct cas_layer *
layer_alloc(struct cas_tree *ct, int flags)
{
    struct cas_layer *L = calloc(1, sizeof *L);

    if (!L)
        return NULL;
    L->ct = ct;
    L->store = cas_tree_cas(ct);
    L->flags = flags;
    L->cur_layer = 0;
    L->max_entries = DEFAULT_MAX_ENTRIES;
    L->max_depth = DEFAULT_MAX_DEPTH;
    return L;
}

struct cas_layer *
cas_layer_new(struct cas_tree *ct, int flags)
{
    struct cas_layer *L = layer_alloc(ct, flags);

    if (!L)
        return NULL;
    L->root = node_new("", CAS_TREE_S_IFDIR | 0755, LAYER_BASE);
    if (!L->root) {
        free(L);
        return NULL;
    }
    L->root->loaded = 1;
    L->root->dirty = 1;                 /* empty tree still commits a root */
    return L;
}

struct cas_layer *
cas_layer_open(struct cas_tree *ct, const char *root_hash, int flags)
{
    struct cas_layer *L = layer_alloc(ct, flags);

    if (!L)
        return NULL;
    L->root = node_new("", CAS_TREE_S_IFDIR | 0755, LAYER_BASE);
    if (!L->root) {
        free(L);
        return NULL;
    }
    snprintf(L->root->hash, sizeof L->root->hash, "%s", root_hash);
    return L;
}

void
cas_layer_free(struct cas_layer *L)
{
    if (!L)
        return;
    node_free(L->root);
    free(L);
}

void
cas_layer_set_limits(struct cas_layer *L, uint64_t max_entries,
                     unsigned max_depth)
{
    if (max_entries)
        L->max_entries = max_entries;
    if (max_depth)
        L->max_depth = max_depth;
}

void
cas_layer_begin(struct cas_layer *L)
{
    L->cur_layer++;
}

/****************************************************************
 * Mutation
 ****************************************************************/

/* Store a leaf entry's blob and record its hash on the node. */
static int
leaf_blob(struct cas_layer *L, const struct cas_layer_ent *e,
          struct lnode *n)
{
    int t = TYPE(e->mode);

    /* A pre-stored blob stands for the entry's content whatever the type:
     * the blob already holds the right bytes (a file's data, a link's
     * target, a device's "major:minor", or nothing).  This is what a diff
     * or a hard link feeds, having only the hash. */
    if (e->blob) {
        snprintf(n->hash, sizeof n->hash, "%s", e->blob);
        return CAS_OK;
    }

    if (t == CAS_TREE_S_IFLNK) {
        const char *s = e->symlink ? e->symlink : "";

        return cas_put_object(L->store, "blob", s, strlen(s), n->hash);
    }
    if (t == CAS_TREE_S_IFCHR || t == CAS_TREE_S_IFBLK) {
        char text[40];
        int len = snprintf(text, sizeof text, "%u:%u",
                           e->devmajor, e->devminor);

        return cas_put_object(L->store, "blob", text, (size_t)len, n->hash);
    }
    if (t == CAS_TREE_S_IFREG) {
        return cas_put_object(L->store, "blob", e->data ? e->data : "",
                              e->data ? e->datalen : 0, n->hash);
    }
    /* IFIFO, IFSOCK: an empty blob. */
    return cas_put_object(L->store, "blob", "", 0, n->hash);
}

int
cas_layer_upsert(struct cas_layer *L, const char *path,
                 const struct cas_layer_ent *e)
{
    char *dirpath;
    const char *base;

    if (dir_and_base(path, &dirpath, &base) != 0)
        return CAS_ENOMEM;
    if (base[0] == '\0' || strcmp(base, ".") == 0 || strcmp(base, "..") == 0) {
        free(dirpath);
        return CAS_ERR;
    }

    struct lnode *dir = NULL;
    int rc = resolve(L, dirpath, 1, 1, &dir);

    free(dirpath);
    if (rc != CAS_OK)
        return rc;
    if (!dir || TYPE(dir->mode) != CAS_TREE_S_IFDIR)
        return CAS_ERR;

    rc = ensure_loaded(L, dir);
    if (rc != CAS_OK)
        return rc;

    struct lnode *existing = find_child(dir, base);

    /* A directory over a directory merges. */
    if (TYPE(e->mode) == CAS_TREE_S_IFDIR && existing &&
        TYPE(existing->mode) == CAS_TREE_S_IFDIR) {
        existing->mode = e->mode;
        existing->uid = e->uid;
        existing->gid = e->gid;
        existing->mtime_s = e->mtime_s;
        existing->mtime_ns = e->mtime_ns;
        existing->layer = L->cur_layer;
        /* A directory's own mode and owner live in its parent's entry,
         * not in its object, so a metadata-only change rewrites the
         * parent and leaves the directory's contents (and hash) alone.
         * Dirtying the directory itself would make commit re-serialize
         * it from children that a merge never needs to fault in. */
        mark_dirty(dir);
        return CAS_OK;
    }

    if (!existing && L->nentries >= L->max_entries)
        return CAS_ERR;

    struct lnode *n = node_new(base, e->mode, L->cur_layer);

    if (!n)
        return CAS_ENOMEM;
    n->uid = e->uid;
    n->gid = e->gid;
    n->mtime_s = e->mtime_s;
    n->mtime_ns = e->mtime_ns;

    if (TYPE(e->mode) == CAS_TREE_S_IFDIR) {
        n->loaded = 1;
        /* A newly created directory has no stored hash yet, so it must be
         * serialized at commit even when it stays empty.  Marking it dirty
         * is what tells commit_node to store it rather than emit its (empty)
         * hash; an auto-created parent gets this through mark_dirty, but an
         * explicit upsert of an empty directory would not otherwise. */
        n->dirty = 1;
    } else {
        rc = leaf_blob(L, e, n);
        if (rc != CAS_OK) {
            node_free(n);
            return rc;
        }
    }

    if (existing)
        remove_child(dir, base);
    else
        L->nentries++;
    if (node_attach(dir, n) != 0) {
        node_free(n);
        return CAS_ENOMEM;
    }
    mark_dirty(dir);
    return CAS_OK;
}

int
cas_layer_delete(struct cas_layer *L, const char *path)
{
    char *dirpath;
    const char *base;

    if (dir_and_base(path, &dirpath, &base) != 0)
        return CAS_ENOMEM;
    if (base[0] == '\0') {
        free(dirpath);
        return CAS_ERR;
    }

    struct lnode *dir = NULL;
    int rc = resolve(L, dirpath, 1, 0, &dir);

    free(dirpath);
    if (rc != CAS_OK)
        return rc;
    if (!dir || TYPE(dir->mode) != CAS_TREE_S_IFDIR)
        return CAS_OK;                  /* parent absent: nothing to delete */

    rc = ensure_loaded(L, dir);
    if (rc != CAS_OK)
        return rc;
    if (find_child(dir, base)) {
        remove_child(dir, base);
        mark_dirty(dir);
    }
    return CAS_OK;
}

int
cas_layer_opaque(struct cas_layer *L, const char *path)
{
    struct lnode *dir = NULL;
    int rc = resolve(L, path, 1, 0, &dir);

    if (rc != CAS_OK)
        return rc;
    if (!dir || TYPE(dir->mode) != CAS_TREE_S_IFDIR)
        return CAS_ENOTFOUND;

    rc = ensure_loaded(L, dir);
    if (rc != CAS_OK)
        return rc;

    size_t w = 0;
    int dropped = 0;

    for (size_t i = 0; i < dir->nch; i++) {
        struct lnode *c = dir->ch[i];

        if (c->layer < L->cur_layer) {
            node_free(c);
            dropped = 1;
        } else {
            dir->ch[w++] = c;
        }
    }
    dir->nch = w;
    if (dropped)
        mark_dirty(dir);
    return CAS_OK;
}

int
cas_layer_stat(struct cas_layer *L, const char *path,
               struct cas_layer_ent *out)
{
    struct lnode *n = NULL;
    int rc = resolve(L, path, 1, 0, &n);

    if (rc != CAS_OK)
        return rc;
    if (!n)
        return CAS_ENOTFOUND;

    memset(out, 0, sizeof *out);
    out->mode = n->mode;
    out->uid = n->uid;
    out->gid = n->gid;
    out->mtime_s = n->mtime_s;
    out->mtime_ns = n->mtime_ns;
    out->blob = n->hash;                /* valid until the next mutation */
    return CAS_OK;
}

/****************************************************************
 * Commit
 ****************************************************************/

static int
commit_node(struct cas_layer *L, struct lnode *n,
            char hash_out[CAS_HASH_HEX + 1])
{
    if (TYPE(n->mode) != CAS_TREE_S_IFDIR || !n->dirty) {
        memcpy(hash_out, n->hash, CAS_HASH_HEX + 1);
        return CAS_OK;
    }

    struct cas_tree_dir d;

    cas_tree_dir_init(&d);

    int rc = CAS_OK;

    for (size_t i = 0; i < n->nch; i++) {
        struct lnode *c = n->ch[i];
        struct cas_tree_entry e;

        memset(&e, 0, sizeof e);
        rc = commit_node(L, c, e.hash);
        if (rc != CAS_OK)
            goto done;
        e.mode = c->mode;
        e.uid = c->uid;
        e.gid = c->gid;
        e.mtime_s = c->mtime_s;
        e.mtime_ns = c->mtime_ns;
        snprintf(e.name, sizeof e.name, "%s", c->name);
        rc = cas_tree_dir_add(&d, &e);
        if (rc != CAS_OK)
            goto done;
    }

    rc = cas_tree_store(L->ct, &d, hash_out);
    if (rc == CAS_OK) {
        memcpy(n->hash, hash_out, CAS_HASH_HEX + 1);
        n->dirty = 0;
    }
done:
    cas_tree_dir_free(&d);
    return rc;
}

int
cas_layer_commit(struct cas_layer *L, char root_out[CAS_HASH_HEX + 1])
{
    return commit_node(L, L->root, root_out);
}

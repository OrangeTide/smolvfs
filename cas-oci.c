/* cas-oci.c : apply a tar layer onto a cas-layer, overlay-aware */
/* Copyright (c) 2026 Jon Mayo <jon@rm-f.net>
 * Licensed under BSD-2-Clause-Patent OR MIT */

#include "cas-oci.h"
#include "cas.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULT_MAX_FILE ((uint64_t)1 << 30)

/****************************************************************
 * Path handling
 ****************************************************************/

/* Normalize an archive path to a clean relative path: drop "" and "."
 * components and any leading slash, and refuse "..", which must never
 * let an entry escape the image root.  Returns a malloc'd string ("" for
 * a path naming the root itself), or NULL on a ".." or OOM. */
static char *
normalize_rel(const char *raw)
{
    char *out = malloc(strlen(raw) + 1);

    if (!out)
        return NULL;

    size_t w = 0;
    const char *p = raw;

    while (*p) {
        while (*p == '/')
            p++;
        if (!*p)
            break;

        const char *s = p;

        while (*p && *p != '/')
            p++;

        size_t len = (size_t)(p - s);

        if (len == 1 && s[0] == '.')
            continue;
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            free(out);
            return NULL;                /* escapes the root */
        }
        if (w)
            out[w++] = '/';
        memcpy(out + w, s, len);
        w += len;
    }
    out[w] = '\0';
    return out;
}

/* The final component of a clean relative path. */
static const char *
base_of(const char *path)
{
    const char *slash = strrchr(path, '/');

    return slash ? slash + 1 : path;
}

/* The parent of a clean relative path, into a fresh string ("" at the
 * top level). */
static char *
dir_of(const char *path)
{
    const char *slash = strrchr(path, '/');

    if (!slash)
        return strdup("");

    char *d = malloc((size_t)(slash - path) + 1);

    if (d) {
        memcpy(d, path, (size_t)(slash - path));
        d[slash - path] = '\0';
    }
    return d;
}

static char *
join(const char *dir, const char *name)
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

/* Does a relative symlink at the clean path `path` reach, with ".."
 * components, above the image root?  The target is resolved against the
 * directory that holds the link, chroot-style: an absolute target restarts
 * at the root and so stays inside it, but a relative target with more ".."
 * than the link is deep escapes.  Returns 1 when it escapes, else 0. */
static int
symlink_escapes(const char *path, const char *target)
{
    if (!target || target[0] == '/')
        return 0;                       /* empty or absolute: stays at root */

    long depth = 0;                     /* components in path, the link last */
    const char *p = path;

    while (*p) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        while (*p && *p != '/')
            p++;
        depth++;
    }
    if (depth > 0)
        depth--;                        /* drop the link's own component */

    for (p = target; *p; ) {
        while (*p == '/')
            p++;
        if (!*p)
            break;

        const char *s = p;

        while (*p && *p != '/')
            p++;

        size_t len = (size_t)(p - s);

        if (len == 1 && s[0] == '.')
            continue;
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            if (depth == 0)
                return 1;               /* climbs above the image root */
            depth--;
        } else {
            depth++;
        }
    }
    return 0;
}

/****************************************************************
 * Entry types
 ****************************************************************/

static int
tree_type(enum cas_tar_type t)
{
    switch (t) {
    case CAS_TAR_REG: return CAS_TREE_S_IFREG;
    case CAS_TAR_DIR: return CAS_TREE_S_IFDIR;
    case CAS_TAR_SYMLINK: return CAS_TREE_S_IFLNK;
    case CAS_TAR_CHR: return CAS_TREE_S_IFCHR;
    case CAS_TAR_BLK: return CAS_TREE_S_IFBLK;
    case CAS_TAR_FIFO: return CAS_TREE_S_IFIFO;
    case CAS_TAR_SOCK: return CAS_TREE_S_IFSOCK;
    default: return -1;                 /* hard link handled separately */
    }
}

/****************************************************************
 * Per-entry application
 ****************************************************************/

static int
apply_whiteout(struct cas_layer *L, const char *path, const char *base)
{
    char *dir = dir_of(path);
    int rc;

    if (!dir)
        return CAS_ENOMEM;

    if (strcmp(base, ".wh..wh..opq") == 0) {
        rc = cas_layer_opaque(L, dir);
        if (rc == CAS_ENOTFOUND)        /* nothing below to hide */
            rc = CAS_OK;
    } else {
        const char *victim = base + 4;  /* past ".wh." */

        if (victim[0] == '\0') {
            free(dir);
            return CAS_ERR;             /* a bare ".wh." names nothing */
        }

        char *vp = join(dir, victim);

        rc = vp ? cas_layer_delete(L, vp) : CAS_ENOMEM;
        free(vp);
    }
    free(dir);
    return rc;
}

static int
apply_hardlink(struct cas_layer *L, const char *path,
               const struct cas_tar_ent *e)
{
    char *target = normalize_rel(e->linkname);

    if (!target)
        return CAS_ERR;

    struct cas_layer_ent st;
    int rc = cas_layer_stat(L, target, &st);

    free(target);
    if (rc != CAS_OK)
        return rc;                      /* target must already be present */

    struct cas_layer_ent up;

    memset(&up, 0, sizeof up);
    up.mode = st.mode;                  /* a hard link shares the inode */
    up.uid = st.uid;
    up.gid = st.gid;
    up.mtime_s = st.mtime_s;
    up.mtime_ns = st.mtime_ns;
    up.blob = st.blob;
    return cas_layer_upsert(L, path, &up);
}

static int
apply_entry(struct cas_layer *L, struct cas_tar *t,
            const struct cas_tar_ent *e, const char *path, uint64_t max_file)
{
    int type = tree_type(e->type);

    if (type < 0)
        return CAS_ERR;

    struct cas_layer_ent up;

    memset(&up, 0, sizeof up);
    up.mode = type | (int)(e->mode & 0777);
    up.uid = (int)e->uid;
    up.gid = (int)e->gid;

    if (type == CAS_TREE_S_IFLNK) {
        if (symlink_escapes(path, e->linkname))
            return CAS_ERR;             /* target climbs above the root */
        up.symlink = e->linkname;
    } else if (type == CAS_TREE_S_IFCHR || type == CAS_TREE_S_IFBLK) {
        up.devmajor = e->devmajor;
        up.devminor = e->devminor;
    } else if (type == CAS_TREE_S_IFREG) {
        if (e->size > max_file)
            return CAS_ERR;

        unsigned char *buf = malloc(e->size ? (size_t)e->size : 1);

        if (!buf)
            return CAS_ENOMEM;

        uint64_t got = 0;

        while (got < e->size) {
            long n = cas_tar_data(t, buf + got, (size_t)(e->size - got));

            if (n <= 0) {
                free(buf);
                return CAS_ERR;         /* truncated member */
            }
            got += (uint64_t)n;
        }
        up.data = buf;
        up.datalen = (size_t)e->size;

        int rc = cas_layer_upsert(L, path, &up);

        free(buf);
        return rc;
    }
    /* IFDIR, IFIFO, IFSOCK carry no content. */
    return cas_layer_upsert(L, path, &up);
}

/****************************************************************
 * Public applier
 ****************************************************************/

/* Count a member against the per-type tally once it has been applied. */
static void
count_entry(struct cas_oci_stats *s, const struct cas_tar_ent *e,
            const char *base, int is_whiteout)
{
    if (!s)
        return;

    if (is_whiteout) {
        if (strcmp(base, ".wh..wh..opq") == 0)
            s->opaque++;
        else
            s->whiteouts++;
        return;
    }

    switch (e->type) {
    case CAS_TAR_REG:      s->files++; break;
    case CAS_TAR_DIR:      s->dirs++; break;
    case CAS_TAR_SYMLINK:  s->symlinks++; break;
    case CAS_TAR_HARDLINK: s->hardlinks++; break;
    case CAS_TAR_CHR:
    case CAS_TAR_BLK:      s->devices++; break;
    case CAS_TAR_FIFO:
    case CAS_TAR_SOCK:     s->fifos++; break;
    }
}

int
cas_oci_apply_layer(struct cas_layer *L, struct cas_tar *t, int flags,
                    uint64_t max_file, struct cas_oci_stats *stats)
{
    if (max_file == 0)
        max_file = DEFAULT_MAX_FILE;

    for (;;) {
        struct cas_tar_ent e;
        int r = cas_tar_next(t, &e);

        if (r < 0)
            return CAS_ERR;
        if (r == 0)
            return CAS_OK;

        /* Per-member tallies, counted for every member the archive
         * presents, before any path check decides its fate. */
        if (stats) {
            stats->entries++;
            if (e.xattrs)
                stats->xattrs++;
            if (e.mode & 07000)
                stats->suid++;
            if (e.uid || e.gid)
                stats->nonroot++;
        }

        char *path = normalize_rel(e.name);

        if (!path)
            return CAS_ERR;             /* unsafe or out-of-memory path */
        if (path[0] == '\0') {          /* the root itself: nothing to do */
            free(path);
            continue;
        }

        const char *base = base_of(path);
        int is_whiteout = (flags & CAS_OCI_WHITEOUTS) &&
                          strncmp(base, ".wh.", 4) == 0;
        int rc;

        if (is_whiteout)
            rc = apply_whiteout(L, path, base);
        else if (e.type == CAS_TAR_HARDLINK)
            rc = apply_hardlink(L, path, &e);
        else
            rc = apply_entry(L, t, &e, path, max_file);

        if (rc == CAS_OK)
            count_entry(stats, &e, base, is_whiteout);

        free(path);
        if (rc != CAS_OK)
            return rc;
    }
}

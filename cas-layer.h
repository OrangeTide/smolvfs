/* cas-layer.h : fold filesystem deltas into a cas-tree root */
/* Copyright (c) 2026 Jon Mayo <jon@rm-f.net>
 * Licensed under BSD-2-Clause-Patent OR MIT */

#ifndef CAS_LAYER_H
#define CAS_LAYER_H

#include "cas-tree.h"

#include <stddef.h>
#include <stdint.h>

/****************************************************************
 * Delta merge
 ****************************************************************
 *
 * A cas_layer is an in-progress tree merge.  Open it empty or from an
 * existing root, apply changes (upsert, delete, opaque), and commit to a
 * new immutable root whose unchanged subtrees are shared with the base
 * by content hash.  See cas-layer.md for the model and terminology.
 *
 * The working tree is built lazily: a directory from the base is read
 * only when a call walks a path through it, and commit rewrites only the
 * directories that changed.  Blobs are stored as they are upserted, so a
 * cas_layer holds structure and hashes, never file contents.
 */

/** Resolve a symlink in intermediate path components, so a link placed
 *  by an earlier change redirects where a later one lands.  An OCI
 *  import wants this; a producer that means literal paths leaves it off.
 */
#define CAS_LAYER_FOLLOW_SYMLINKS 0x1

/** An entry to place.  mode carries a CAS_TREE_S_* type and permission
 *  bits and is stored verbatim: policy such as dropping setuid belongs
 *  to the producer, before the call.  Content is given by exactly one
 *  of the fields below, matched to the type:
 *    IFREG          blob, or data/datalen, or neither for an empty file
 *    IFLNK          symlink (the target text)
 *    IFCHR, IFBLK   devmajor/devminor
 *    IFDIR          none (a directory holds no blob)
 *    IFIFO, IFSOCK  none (stored as an empty blob)
 *
 *  blob, when set, supplies the entry's content for ANY non-directory
 *  type and overrides the type-specific fields: the hash must already
 *  name a blob holding the right bytes for the type (a file's data, a
 *  link's target, a device's "major:minor", or empty).  This is what a
 *  diff or a hard link passes, having only the hash.
 */
struct cas_layer_ent {
    int mode;
    int uid, gid;
    int64_t mtime_s;
    int32_t mtime_ns;
    const char *blob;               /* hash of an already-stored blob */
    const void *data;               /* raw bytes, stored by the call */
    size_t datalen;
    const char *symlink;            /* target text, for an IFLNK */
    unsigned devmajor, devminor;
};

struct cas_layer;

/** Start from an empty tree.  flags is a bitwise OR of CAS_LAYER_*. */
struct cas_layer *cas_layer_new(struct cas_tree *ct, int flags);

/** Start from an existing root.  The root is read lazily. */
struct cas_layer *cas_layer_open(struct cas_tree *ct, const char *root_hash,
                                 int flags);

void cas_layer_free(struct cas_layer *L);

/** Bound the working tree.  0 for either argument keeps its default. */
void cas_layer_set_limits(struct cas_layer *L, uint64_t max_entries,
                          unsigned max_depth);

/** Mark the start of a layer, for opaque-directory semantics.  A flat
 *  delta calls this once; an N-layer image calls it before each layer.
 */
void cas_layer_begin(struct cas_layer *L);

/** Create or replace the entry at path, creating missing parent
 *  directories.  A directory upserted over an existing directory merges
 *  (its children are kept, its metadata updated); every other case
 *  replaces.  Returns CAS_OK, or a CAS error.
 */
int cas_layer_upsert(struct cas_layer *L, const char *path,
                     const struct cas_layer_ent *e);

/** Remove the entry at path.  Absent is not an error (a whiteout may
 *  name something no layer here created).  Returns CAS_OK or a CAS
 *  error.
 */
int cas_layer_delete(struct cas_layer *L, const char *path);

/** Drop every entry in the directory at path inherited rather than
 *  re-added by the current layer.  Returns CAS_OK, CAS_ENOTFOUND if the
 *  path is not a directory, or a CAS error.
 */
int cas_layer_opaque(struct cas_layer *L, const char *path);

/** Read the current entry at path.  On success *out holds its metadata,
 *  and out->blob points at the entry's hash, valid until the next
 *  mutation of this cas_layer; a caller that keeps it past then must
 *  copy it.  Returns CAS_OK, CAS_ENOTFOUND, or a CAS error.
 */
int cas_layer_stat(struct cas_layer *L, const char *path,
                   struct cas_layer_ent *out);

/** Serialize the working tree and return the root hash.  A subtree
 *  untouched since the base keeps its hash and is not rewritten.
 */
int cas_layer_commit(struct cas_layer *L, char root_out[CAS_HASH_HEX + 1]);

#endif /* CAS_LAYER_H */

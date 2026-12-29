/* cas-sync.h : diff two tree roots and find the objects a peer lacks */
/* Copyright (c) 2026 Jon Mayo <jon@rm-f.net>
 * Licensed under BSD-2-Clause-Patent OR MIT */

#ifndef CAS_SYNC_H
#define CAS_SYNC_H

#include "cas-tree.h"
#include "cas-layer.h"

/****************************************************************
 * Sync producer side
 ****************************************************************
 *
 * Two computations over committed tree roots, the producer side of the
 * model in cas-layer.md.  Both lean on content addressing: an unchanged
 * subtree has the same hash on both sides, so it is recognized by a
 * single comparison and skipped, and the work scales with the
 * divergence, not the tree.
 *
 *   cas_sync_diff     the change set that turns one root into another,
 *                     as a stream of upsert and delete operations.
 *   cas_sync_apply    the same, applied straight into a cas_layer.
 *   cas_sync_missing  the objects reachable from one root and not from
 *                     another: what a peer holding the first must fetch
 *                     to hold the second.
 *
 * These walk filesystem tree roots (plain `tree`/`htree` directories with
 * blob, symlink, device and directory entries).  An imageset or a signed
 * topic head is not a tree root and is out of scope here.
 */

/** What a diff reports at a path. */
enum cas_sync_op {
    CAS_SYNC_UPSERT,   /* create or replace; e describes the new entry */
    CAS_SYNC_DELETE,   /* remove; e is NULL */
};

/** Called once per change, parents before children.  path is the full
 *  path from the root, without a leading slash.  For an upsert e is the
 *  new-side entry (mode, owner, mtime, and the object hash); for a delete
 *  e is NULL.  Return CAS_OK to continue; any other value stops the walk
 *  and becomes cas_sync_diff's result.
 */
typedef int (*cas_sync_diff_fn)(enum cas_sync_op op, const char *path,
                                const struct cas_tree_entry *e, void *ctx);

/** Report the changes from base_root to new_root.  Either hash may be ""
 *  for an empty tree (so "" to new_root enumerates all of new_root as
 *  upserts).  Returns CAS_OK, the stopping value a callback returned, or
 *  a CAS error.
 */
int cas_sync_diff(struct cas_tree *ct, const char *base_root,
                  const char *new_root, cas_sync_diff_fn fn, void *ctx);

/** Apply the base_root to new_root change set into L, which must be open
 *  on base_root with symlink following off (diff paths are literal).
 *  After commit, L yields new_root.  Returns CAS_OK or a CAS error.
 */
int cas_sync_apply(struct cas_tree *ct, const char *base_root,
                   const char *new_root, struct cas_layer *L);

/** Called once per missing object hash.  Return CAS_OK to continue; any
 *  other value stops the walk and becomes cas_sync_missing's result.
 */
typedef int (*cas_sync_missing_fn)(const char *hash, void *ctx);

/** Report every object reachable from want_root but not from have_root,
 *  each hash once.  A subtree whose hash is already reachable from
 *  have_root is skipped whole.  have_root may be "" (the peer has
 *  nothing), which reports all of want_root.  Returns CAS_OK or a CAS
 *  error.
 */
int cas_sync_missing(struct cas_tree *ct, const char *have_root,
                     const char *want_root, cas_sync_missing_fn fn,
                     void *ctx);

/** Write a pack at `path` of the objects want_root has and have_root
 *  lacks: the missing set of cas_sync_missing, materialized for a peer
 *  to import (with cas_pack_import, which verifies each object).  The
 *  pack is drawn from both loose and packed objects, so it is complete
 *  however the store holds them.  policy and codec set compression (a
 *  CAS_COMPRESS_* mode and a codec tag from cas-codec.h; pass
 *  CAS_COMPRESS_NEVER / CAS_CODEC_NONE for none).  When nothing is
 *  missing no pack is written.  `path` must not be the store's own pack.
 *  Returns CAS_OK or a CAS error.
 */
int cas_sync_pack_missing(struct cas_tree *ct, const char *have_root,
                          const char *want_root, const char *path,
                          int policy, int codec);

#endif /* CAS_SYNC_H */

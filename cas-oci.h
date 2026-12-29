/* cas-oci.h : apply a tar layer onto a cas-layer, overlay-aware */
/* Copyright (c) 2026 Jon Mayo <jon@rm-f.net>
 * Licensed under BSD-2-Clause-Patent OR MIT */

#ifndef CAS_OCI_H
#define CAS_OCI_H

#include "cas-layer.h"
#include "cas-tar.h"

#include <stdint.h>

/****************************************************************
 * Tar layer application
 ****************************************************************
 *
 * Turn a tar stream into cas_layer operations: the glue between cas-tar
 * and cas-layer.  Each archive member becomes an upsert, a hard link is
 * resolved against what the layer already holds, and, under
 * CAS_OCI_WHITEOUTS, the overlay conventions are decoded -- a ".wh.NAME"
 * entry deletes NAME and a ".wh..wh..opq" entry marks its directory
 * opaque (see cas-layer.md).  Without that flag every member is an
 * upsert, which is a plain tarball import.
 *
 * This is the whole OCI-specific surface that belongs in the library.
 * Reading the image's JSON (index, manifest, config), verifying layer
 * digests and diff_ids, selecting a platform, decompressing layers, and
 * talking to a registry stay with the caller; cas-tar takes already
 * decompressed bytes, so the caller wraps its source to inflate.
 *
 * Call cas_layer_begin before each layer so opaque directories resolve
 * against the right inherited set, and open the cas_layer with
 * CAS_LAYER_FOLLOW_SYMLINKS: an OCI layer expects a symlink in a path to
 * redirect where a later entry lands.
 *
 * Timestamps are not carried (cas-tar does not expose them); entries are
 * stored with a zero mtime.  Ownership comes from the tar header
 * verbatim, and permission bits are masked to the low nine (0777): the
 * setuid, setgid, and sticky bits are dropped, since an image's
 * special-permission bits carry no meaning for a content-addressed tree
 * and dropping them keeps identical content deduplicating.  A caller that
 * needs a different id or permission policy post-processes the result.
 */

/** Decode the overlay whiteout and opaque markers. */
#define CAS_OCI_WHITEOUTS 0x1

/** Counts gathered while applying, for a caller that reports what an
 *  import did.  Every field is incremented and never reset, so a caller
 *  zeroes the struct once and passes it to each layer to accumulate a
 *  whole-image total.  `devices` is character plus block devices, `fifos`
 *  is fifos plus sockets.  `suid` counts members whose mode carried a
 *  setuid, setgid, or sticky bit (dropped on store), `xattrs` members
 *  that carried SCHILY.xattr records (dropped), and `nonroot` members
 *  with a non-zero uid or gid (recorded in the tree).
 */
struct cas_oci_stats {
    uint64_t entries;       /* archive members seen, whiteouts included */
    uint64_t files;
    uint64_t dirs;
    uint64_t symlinks;
    uint64_t hardlinks;
    uint64_t devices;
    uint64_t fifos;
    uint64_t whiteouts;
    uint64_t opaque;
    uint64_t xattrs;
    uint64_t suid;
    uint64_t nonroot;
};

/** Apply every member of the tar stream t onto L.  max_file caps a
 *  single regular file's size (0 selects a built-in default), since the
 *  applier is the thing reading the archive and so owns that bound.  When
 *  stats is non-NULL its fields are incremented as members are applied
 *  (see cas_oci_stats); pass NULL to count nothing.  Returns CAS_OK, or a
 *  CAS error on a malformed archive, an unsafe path (an entry name, hard
 *  link target, or relative symlink target that escapes the root with
 *  ".."), a hard link whose target is not present, a file past the cap, or
 *  a store failure.  An absolute symlink target is kept as stored, since a
 *  chroot-style resolver (as cas-layer follows one) reads it from the root.
 */
int cas_oci_apply_layer(struct cas_layer *L, struct cas_tar *t, int flags,
                        uint64_t max_file, struct cas_oci_stats *stats);

#endif /* CAS_OCI_H */

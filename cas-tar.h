/* cas-tar.h : streaming tar reader (ustar / pax / GNU) */
/* Copyright (c) 2026 Jon Mayo <jon@rm-f.net>
 * Licensed under BSD-2-Clause-Patent OR MIT */

#ifndef CAS_TAR_H
#define CAS_TAR_H

#include <stddef.h>
#include <stdint.h>

/****************************************************************
 * A read-only tar reader
 ****************************************************************
 *
 * The reader pulls already-decompressed bytes from a caller-supplied
 * source and yields one entry at a time.  Compression is the caller's
 * concern: wrap the source so it inflates, and this sees plain tar.
 *
 * It understands the ustar base format, the ustar name/prefix split,
 * pax extended headers (path, linkpath, size, and the presence of
 * SCHILY.xattr records), and the GNU long-name and long-link entries.
 * GNU sparse files are rejected.  The entry type is reported as a
 * cas_tar_type so a consumer never has to know tar typeflag bytes.
 */

enum cas_tar_type {
    CAS_TAR_REG,       /* regular file (data follows) */
    CAS_TAR_DIR,       /* directory */
    CAS_TAR_SYMLINK,   /* symbolic link; linkname is the target */
    CAS_TAR_HARDLINK,  /* hard link; linkname is the target path */
    CAS_TAR_CHR,       /* character device; devmajor/devminor set */
    CAS_TAR_BLK,       /* block device; devmajor/devminor set */
    CAS_TAR_FIFO,      /* named pipe */
    CAS_TAR_SOCK,      /* socket */
};

/** One archive member.  name and linkname point into storage owned by
 *  the reader and stay valid only until the next cas_tar_next.  mode is
 *  the stored permission bits (0..07777), without any type bits; the
 *  type is in `type`.
 */
struct cas_tar_ent {
    enum cas_tar_type type;
    const char *name;
    const char *linkname;   /* "" when not a link */
    uint64_t size;          /* data bytes following (0 for non-regular) */
    unsigned mode;
    unsigned uid, gid;
    unsigned devmajor, devminor;
    int xattrs;             /* nonzero if SCHILY.xattr.* records were seen */
};

/** Pull up to n bytes into buf.  Returns the count (a short read is
 *  fine), 0 at end of input, or -1 on error.
 */
typedef long (*cas_tar_read_fn)(void *ctx, void *buf, size_t n);

struct cas_tar;

/** Open a reader over a byte source.  Returns NULL on allocation
 *  failure.
 */
struct cas_tar *cas_tar_open(cas_tar_read_fn read_fn, void *ctx);

/** Release a reader. */
void cas_tar_free(struct cas_tar *t);

/** Advance to the next entry, skipping any unread data of the current
 *  one.  Returns 1 with *e filled, 0 at the end of the archive, or -1 on
 *  a malformed archive or a read error.
 */
int cas_tar_next(struct cas_tar *t, struct cas_tar_ent *e);

/** Read up to cap bytes of the current entry's data.  Returns the count,
 *  0 at the end of this entry's data, or -1 on error.
 */
long cas_tar_data(struct cas_tar *t, void *buf, size_t cap);

#endif /* CAS_TAR_H */

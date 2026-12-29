/* cas-sync-pull.c : reference depot-to-depot pull for smolvfs.
 *
 * Pulls a ref from a source depot into a local depot, transferring only
 * the objects the local depot does not already hold.  It is the pack
 * transport sketched in cas-layer.md: the receiver tells the sender what
 * root it already has, the sender packs the difference with
 * cas_sync_pack_missing, and the receiver imports that pack with
 * cas_pack_import and advances its ref.  Re-running after the source
 * changes transfers only the new objects.
 *
 * Both depots are directories on this machine and the pack is written to
 * a file, so the "wire" here is the filesystem.  Nothing in the two
 * halves is tied to that: the sender needs only the source depot and the
 * receiver's have-root, and the receiver needs only the pack bytes.  Put
 * a socket, an HTTP body, or a copied file between them and the same two
 * calls do a real network pull.  A registry client would live on the
 * sender's side of that line, outside the library.
 *
 * This is a worked example, not part of the library.  It links against
 * the smolvfs objects and needs no other dependency.  Build compressed
 * depots with MINIZ=1; the pack itself is written uncompressed here to
 * keep the example free of codec configuration.
 *
 * Usage: cas-sync-pull <source-depot> <ref-name> <local-depot>
 *   e.g. cas-sync-pull ./origin main ./cache
 *
 * PUBLIC DOMAIN (CC0-1.0)
 */

#define _POSIX_C_SOURCE 200809L

#include "cas.h"
#include "cas-tree.h"
#include "cas-sync.h"
#include "cas-pack.h"
#include "cas-codec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void
usage(void)
{
    fprintf(stderr,
            "usage: cas-sync-pull <source-depot> <ref-name> <local-depot>\n");
}

int
main(int argc, char **argv)
{
    if (argc != 4) {
        usage();
        return 2;
    }

    const char *src_dir = argv[1];
    const char *ref = argv[2];
    const char *dst_dir = argv[3];

    int status = 1;

    /* The source is read-only: a pull never writes it, and a read-only
     * open lets the sender serve while a writer holds the depot. */
    struct cas *src = cas_new_ro(src_dir);
    struct cas *dst = cas_new(dst_dir);

    if (!src || !dst) {
        fprintf(stderr, "cas-sync-pull: cannot open depots\n");
        goto out_stores;
    }

    struct cas_tree *src_ct = cas_tree_new(src);
    struct cas_tree *dst_ct = cas_tree_new(dst);

    if (!src_ct || !dst_ct) {
        fprintf(stderr, "cas-sync-pull: out of memory\n");
        goto out_trees;
    }

    /* The receiver's side: what root do we already have under this ref?
     * A missing ref means we have nothing, which the sender reads as the
     * empty have-root and packs the whole target. */
    char want[CAS_HASH_HEX + 1];
    char have[CAS_HASH_HEX + 1] = "";

    if (cas_tree_ref_read(src_ct, ref, want) != CAS_OK) {
        fprintf(stderr, "cas-sync-pull: source has no ref '%s'\n", ref);
        goto out_trees;
    }

    int rc = cas_tree_ref_read(dst_ct, ref, have);

    if (rc != CAS_OK && rc != CAS_ENOTFOUND) {
        fprintf(stderr, "cas-sync-pull: cannot read local ref '%s'\n", ref);
        goto out_trees;
    }

    if (strcmp(have, want) == 0) {
        printf("already up to date at %s\n", want);
        status = 0;
        goto out_trees;
    }

    /* A unique pack path to stand in for the wire.  cas_sync_pack_missing
     * writes through a temporary and renames onto this, so a crash leaves
     * no half-written pack in place. */
    char packpath[512];

    if (snprintf(packpath, sizeof packpath, "%s/.cas-sync-pull.%ld.pack",
                 dst_dir, (long)getpid()) >= (int)sizeof packpath) {
        fprintf(stderr, "cas-sync-pull: path too long\n");
        goto out_trees;
    }

    /* The sender's side: pack the objects want has and have lacks.  In a
     * real deployment this runs wherever the source depot lives, with
     * have-root arriving from the receiver over the wire. */
    if (cas_sync_pack_missing(src_ct, have, want, packpath,
                              CAS_COMPRESS_NEVER, CAS_CODEC_NONE) != CAS_OK) {
        fprintf(stderr, "cas-sync-pull: cannot build the delta pack\n");
        goto out_trees;
    }

    /* Ship the pack (here, open the file) and import it.  An empty delta
     * writes no pack: the target is already reachable from have, so there
     * is nothing to transfer and only the ref moves. */
    struct cas_pack *pack = cas_pack_open(packpath);
    uint64_t total = 0, stored = 0;

    if (pack) {
        rc = cas_pack_import(pack, dst, CAS_COMPRESS_NEVER, CAS_CODEC_NONE,
                             cas_tree_check_object, &total, &stored);
        cas_pack_close(pack);
        unlink(packpath);
        if (rc != CAS_OK) {
            fprintf(stderr, "cas-sync-pull: import failed (%d)\n", rc);
            goto out_trees;
        }
    }

    /* The target is now present locally; advance the ref to match. */
    if (cas_tree_ref_commit(dst_ct, ref, want, "pulled") != CAS_OK) {
        fprintf(stderr, "cas-sync-pull: cannot update local ref\n");
        goto out_trees;
    }

    printf("pulled %s to %s: %llu objects received, %llu new\n",
           ref, want, (unsigned long long)total, (unsigned long long)stored);
    status = 0;

out_trees:
    cas_tree_free(src_ct);
    cas_tree_free(dst_ct);
out_stores:
    cas_free(src);
    cas_free(dst);
    return status;
}

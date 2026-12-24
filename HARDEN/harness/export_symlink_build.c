/* HARDEN harness builder: create a depot whose root tree holds a symlink
 * entry whose target is an absolute path on the host.  castool export of
 * this tree must refuse the link rather than create it, so a later writer
 * cannot be redirected onto the host filesystem through it (H-059).
 *
 * Uses only the public library API.  See export_symlink.sh and README.md. */

#include "cas.h"
#include "cas-tree.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int
main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s <depot> <absolute-target>\n", argv[0]);
        return 2;
    }

    const char *target = argv[2];
    struct cas *store = cas_new(argv[1]);

    if (!store) {
        fprintf(stderr, "cas_new failed\n");
        return 2;
    }

    struct cas_tree *ct = cas_tree_new(store);

    if (!ct) {
        cas_free(store);
        return 2;
    }

    /* a symlink object: its content is the (absolute) target path */
    char lhash[CAS_HASH_HEX + 1];

    if (cas_put(store, target, strlen(target), lhash) != CAS_OK)
        return 2;

    struct cas_tree_dir root;

    cas_tree_dir_init(&root);

    struct cas_tree_entry le = { .mode = CAS_TREE_S_IFLNK | 0777 };

    memcpy(le.hash, lhash, CAS_HASH_HEX + 1);
    strcpy(le.name, "link");
    if (cas_tree_dir_add(&root, &le) != CAS_OK) {
        fprintf(stderr, "add symlink entry failed\n");
        return 2;
    }

    char roothash[CAS_HASH_HEX + 1];

    if (cas_tree_store(ct, &root, roothash) != CAS_OK)
        return 2;
    cas_tree_dir_free(&root);

    if (cas_tree_ref_commit(ct, "evil", roothash, "harden") != CAS_OK)
        return 2;

    cas_tree_free(ct);
    cas_free(store);
    printf("built depot %s ref 'evil' root %s\n", argv[1], roothash);
    return 0;
}

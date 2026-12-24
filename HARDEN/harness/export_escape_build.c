/* HARDEN harness builder: create a depot whose root tree has a ".."
 * directory entry pointing at a subtree that holds a file.  castool export
 * of this tree, without the export-layer guard, writes that file into the
 * PARENT of the destination directory.
 *
 * cas_tree_dir_add now rejects "." and ".." (H-036), so the root tree is
 * written as raw tree text through cas_put_object rather than built through
 * the dir API.  The load path still accepts such an object, so this keeps
 * exercising the export-layer guard (H-057) that is the real subject here.
 *
 * Builds the malicious input for the export-escape falsifier; see
 * export_escape.sh and README.md. */

#include "cas.h"
#include "cas-tree.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int
main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <depot>\n", argv[0]);
        return 2;
    }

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

    /* the payload to drop outside the destination */
    char bhash[CAS_HASH_HEX + 1];
    if (cas_put(store, "pwned by HARDEN\n", 16, bhash) != CAS_OK)
        return 2;

    /* a subtree holding one file named "pwned" */
    struct cas_tree_dir sub;
    cas_tree_dir_init(&sub);
    struct cas_tree_entry fe = { .mode = CAS_TREE_S_IFREG | 0644 };
    memcpy(fe.hash, bhash, CAS_HASH_HEX + 1);
    strcpy(fe.name, "pwned");
    if (cas_tree_dir_add(&sub, &fe) != CAS_OK) {
        fprintf(stderr, "add file entry failed\n");
        return 2;
    }
    char subhash[CAS_HASH_HEX + 1];
    if (cas_tree_store(ct, &sub, subhash) != CAS_OK)
        return 2;
    cas_tree_dir_free(&sub);

    /* A root tree whose only entry is a ".." directory pointing at the
     * subtree, written as raw tree text (mode 0040755 = directory) so it
     * bypasses cas_tree_dir_add's "." / ".." rejection (H-036).  The load
     * path still accepts such an object, so this keeps exercising the
     * export-layer guard (H-057). */
    char text[256];
    int n = snprintf(text, sizeof(text), "%%040755 0 0 0 0 %s ..\n",
                     subhash);
    if (n < 0 || n >= (int)sizeof(text)) {
        fprintf(stderr, "root tree text too long\n");
        return 2;
    }
    char roothash[CAS_HASH_HEX + 1];
    if (cas_put_object(store, "tree", text, (size_t)n, roothash) != CAS_OK)
        return 2;

    if (cas_tree_ref_commit(ct, "evil", roothash, "harden") != CAS_OK)
        return 2;

    cas_tree_free(ct);
    cas_free(store);
    printf("built depot %s ref 'evil' root %s\n", argv[1], roothash);
    return 0;
}

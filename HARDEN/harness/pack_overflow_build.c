/* pack_overflow_build.c : falsifier for the pack footer count overflow.
 *
 * Crafts a 64-byte pack file that is nothing but a footer, with a footer
 * object count chosen so that count * CAS_PACK_BLOCK + CAS_PACK_BLOCK wraps
 * size_t back to zero.  Before the bound check in cas_pack_open, the wrapped
 * tail_size slips past the "tail_size > filesz" guard, index lands one past
 * the end of the mapping, and check_len (index_size + 16) is a near-SIZE_MAX
 * value, so cas_digest reads far out of bounds.
 *
 * With the fix (count bounded against the file's slot capacity) cas_pack_open
 * returns NULL and this program prints "survived".  Without it, the Address
 * Sanitizer reports a heap/global buffer overflow in cas_digest.
 */

#include "cas-pack.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int
main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <packfile>\n", argv[0]);
        return 2;
    }

    const char *path = argv[1];

    /* A single 64-byte footer block, no index, no data. */
    unsigned char block[CAS_PACK_BLOCK];

    memset(block, 0, sizeof(block));

    static const unsigned char magic[] = CAS_PACK_FOOTER_MAGIC_V1;

    memcpy(block, magic, CAS_PACK_MAGIC_LEN);

    /* count = 2^58 - 1.  index_size = count * 64 = 2^64 - 64 (wraps to -64),
     * tail_size = index_size + 64 = 0, so the guard passes; index = map + 64
     * (one past end) and check_len = index_size + 16 is ~SIZE_MAX. */
    uint64_t count = ((uint64_t)1 << 58) - 1;

    /* store little-endian at PACK_FT_COUNT (offset 8) */
    for (int i = 0; i < 8; i++)
        block[8 + i] = (unsigned char)(count >> (8 * i));

    FILE *fp = fopen(path, "wb");

    if (!fp) {
        perror("fopen");
        return 2;
    }
    if (fwrite(block, 1, sizeof(block), fp) != sizeof(block)) {
        perror("fwrite");
        fclose(fp);
        return 2;
    }
    fclose(fp);

    struct cas_pack *pack = cas_pack_open(path);

    if (pack) {
        /* Should be unreachable with a valid checksum; if a future change
         * accepted it, a lookup would read out of bounds too. */
        cas_pack_close(pack);
        printf("OPENED: pack with %llu-slot count accepted\n",
               (unsigned long long)count);
        return 1;
    }

    printf("survived\n");
    return 0;
}

/* cas-codec-zstd.c : bundled zstd codec for CAS via libzstd */
/* PUBLIC DOMAIN (CC0-1.0) */

/*
 * Optional. Compiled only when built with -DCAS_WITH_ZSTD, this
 * provides a zstd codec that cas-codec.c places in the codec table
 * for the CAS_CODEC_ZSTD ('S') tag.  It links the system libzstd
 * (-lzstd); unlike miniz, no copy is vendored, since zstd is large
 * and almost always already present where a consumer wants it.  An
 * application that would rather bring its own zstd can leave this
 * file out and supply compatible functions via CAS_CODEC_USER.
 *
 * Compression favours ratio over speed (objects are written once
 * and read many times), so the encoder runs at a high level.  The
 * level is compile-time overridable with -DCAS_ZSTD_LEVEL=n.
 */

#include "cas-codec.h"
#include "cas.h"

#include <zstd.h>

#include <stddef.h>

#ifndef CAS_ZSTD_LEVEL
#define CAS_ZSTD_LEVEL 19
#endif

int
cas_zstd_decode(const void *in, size_t inlen, void *out, size_t outlen)
{
    /* Require the payload to be exactly one zstd frame with no trailing
     * bytes, mirroring the miniz codec's whole-input-consumed check: a
     * padded payload must not slip past the caller's inflation-ratio cap
     * while a tiny effective stream expands to the full declared
     * plaintext (H-045). */
    size_t framelen = ZSTD_findFrameCompressedSize(in, inlen);

    if (ZSTD_isError(framelen) || framelen != inlen)
        return CAS_ERR;

    /* The caller knows the exact plaintext length, so the frame must
     * reproduce exactly outlen bytes.  ZSTD_decompress rejects a frame
     * whose content size exceeds outlen; a shorter result is caught by
     * the length check. */
    size_t n = ZSTD_decompress(out, outlen, in, inlen);

    if (ZSTD_isError(n) || n != outlen)
        return CAS_ERR;
    return CAS_OK;
}

int
cas_zstd_encode(const void *in, size_t inlen, void *out, size_t *outlen)
{
    /* ZSTD_compress embeds the content size in the frame header, which
     * cas_zstd_decode relies on to size the output. */
    size_t n = ZSTD_compress(out, *outlen, in, inlen, CAS_ZSTD_LEVEL);

    if (ZSTD_isError(n))
        return CAS_ERR;
    *outlen = n;
    return CAS_OK;
}

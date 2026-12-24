/* sign_user_build.c : falsifier for the CAS_SIGN_USER backend hook.
 *
 * cas-sign.h documents that an application supplies its own signer with
 *     #define CAS_SIGN_USER(X) X(sign_fn, check_fn)
 * The finding (H-050) was that the CAS_SIGN_USER branch defined no
 * SIGN_BACKEND_* macros, so the supplied signer was never dispatched:
 * cas_sign_available() returned 0 and every sign and check failed
 * ENOBACKEND.
 *
 * This program supplies a trivial deterministic backend, then checks that
 * the backend is actually reached: cas_sign_available() must report 1, and
 * a record signed with sign_user_sign must verify through sign_user_check
 * in cas_vrec_decode.  With the fix it prints "survived"; without it,
 * cas_vrec_encode returns CAS_SIGN_ENOBACKEND and it prints "ENOBACKEND".
 *
 * cas-sign.c is compiled fresh with -include sign_user_backend.h, which
 * declares the two functions and defines the CAS_SIGN_USER hook.
 */

#include "cas-sign.h"
#include "cas.h"

#include <stdio.h>
#include <string.h>

/* A deterministic 64-byte "signature": two chained BLAKE2b-256 digests of
 * the signed bytes.  It ignores the key, which is all this test needs: the
 * point is to prove the dispatch reaches the application functions, not to
 * be cryptographically sound. */
static void
stub_sig(const void *msg, size_t len, unsigned char sig[CAS_SIGN_SIG_LEN])
{
    cas_digest(msg, len, sig);
    cas_digest(sig, CAS_HASH_LEN, sig + CAS_HASH_LEN);
}

int
sign_user_sign(unsigned char sig[CAS_SIGN_SIG_LEN],
               const unsigned char sk[CAS_SIGN_SECKEY_LEN],
               const void *msg, size_t len)
{
    (void)sk;
    stub_sig(msg, len, sig);
    return 0;
}

int
sign_user_check(const unsigned char sig[CAS_SIGN_SIG_LEN],
                const unsigned char pk[CAS_SIGN_PUBKEY_LEN],
                const void *msg, size_t len)
{
    (void)pk;

    unsigned char want[CAS_SIGN_SIG_LEN];

    stub_sig(msg, len, want);
    return memcmp(sig, want, CAS_SIGN_SIG_LEN) == 0 ? 0 : -1;
}

int
main(void)
{
    if (!cas_sign_available()) {
        printf("ENOBACKEND: CAS_SIGN_USER backend not dispatched\n");
        return 1;
    }

    struct cas_vrec v = {0};

    /* A fixed non-zero public key; the stub backend does not use it, and
     * cas_vrec_encode derives topic_id from it. */
    for (int i = 0; i < CAS_SIGN_PUBKEY_LEN; i++)
        v.pubkey[i] = (unsigned char)(i + 1);

    v.seq = 1;
    v.timestamp = 0;
    memset(v.root, '0', CAS_HASH_HEX);
    v.root[CAS_HASH_HEX] = '\0';
    v.prev[0] = '\0';

    unsigned char sk[CAS_SIGN_SECKEY_LEN] = {0};
    unsigned char rec[CAS_VREC_LEN];

    int rc = cas_vrec_encode(&v, sk, rec);

    if (rc != CAS_OK) {
        printf("ENOBACKEND: cas_vrec_encode returned %d\n", rc);
        return 1;
    }

    struct cas_vrec out;

    rc = cas_vrec_decode(rec, sizeof(rec), &out);
    if (rc != CAS_OK) {
        printf("FAIL: cas_vrec_decode returned %d (dispatch wrong)\n", rc);
        return 1;
    }

    printf("survived\n");
    return 0;
}

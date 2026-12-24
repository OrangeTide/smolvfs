/* sign_user_backend.h : a stub application signing backend for the H-050
 * falsifier.  Force-included (cc -include) when compiling cas-sign.c so that
 * CAS_SIGN_USER is defined before cas-sign.c tests for it.  The two backend
 * functions are defined in sign_user_build.c. */

#include "cas-sign.h"

int sign_user_sign(unsigned char sig[CAS_SIGN_SIG_LEN],
                   const unsigned char sk[CAS_SIGN_SECKEY_LEN],
                   const void *msg, size_t len);
int sign_user_check(const unsigned char sig[CAS_SIGN_SIG_LEN],
                    const unsigned char pk[CAS_SIGN_PUBKEY_LEN],
                    const void *msg, size_t len);

/* The documented hook form: an X-macro naming the sign and check functions. */
#define CAS_SIGN_USER(X) X(sign_user_sign, sign_user_check)

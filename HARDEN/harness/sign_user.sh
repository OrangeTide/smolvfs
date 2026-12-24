#!/bin/sh
# Falsifier for the CAS_SIGN_USER backend hook (H-050).
#
# cas-sign.h documents that an application supplies its own signer with
#   #define CAS_SIGN_USER(X) X(sign_fn, check_fn)
# The finding was that the branch defined no SIGN_BACKEND_* macros, so the
# supplied signer was never dispatched and every sign/check failed ENOBACKEND.
#
#   PASS (finding absent / fixed): prints "survived"; the stub backend signs
#                                  and verifies a version record.
#   FAIL (finding present):        prints "ENOBACKEND..."; the backend is not
#                                  reached.
#
# Usage: HARDEN/harness/sign_user.sh [repo-root]
set -e

R="${1:-$(cd "$(dirname "$0")/../.." && pwd)}"
H="$R/HARDEN/harness"
W="$(mktemp -d)"
trap 'rm -rf "$W"' EXIT

# cas-sign.c is compiled fresh with the user backend force-included, so
# CAS_SIGN_USER is defined before cas-sign.c tests for it.
cc -g -I "$R" -include "$H/sign_user_backend.h" -o "$W/build" \
   "$H/sign_user_build.c" \
   "$R/cas-sign.c" "$R/cas.c" "$R/cas-codec.c" "$R/cas-pack.c" \
   -D_DARWIN_C_SOURCE -D_DEFAULT_SOURCE

"$W/build"

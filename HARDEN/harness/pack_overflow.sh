#!/bin/sh
# Falsifier for the pack footer object-count overflow in cas_pack_open.
#
# A crafted 64-byte pack (footer only) names 2^58-1 objects.  Without the
# bound check, count * CAS_PACK_BLOCK + CAS_PACK_BLOCK wraps size_t to zero,
# the "tail_size > filesz" guard passes, and cas_digest reads out of bounds.
#
#   PASS (finding absent / fixed): prints "survived"; cas_pack_open returns NULL.
#   FAIL (finding present):        AddressSanitizer reports an out-of-bounds
#                                  read in cas_digest, and the process aborts.
#
# Usage: HARDEN/harness/pack_overflow.sh [repo-root]
set -e

R="${1:-$(cd "$(dirname "$0")/../.." && pwd)}"
H="$R/HARDEN/harness"
W="$(mktemp -d)"
trap 'rm -rf "$W"' EXIT

cc -g -fsanitize=address,undefined -I "$R" -o "$W/build" \
   "$H/pack_overflow_build.c" \
   "$R/cas-pack.c" "$R/cas.c" "$R/cas-codec.c" \
   -D_DARWIN_C_SOURCE -D_DEFAULT_SOURCE

"$W/build" "$W/evil.pack"

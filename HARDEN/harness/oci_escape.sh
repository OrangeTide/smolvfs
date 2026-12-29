#!/bin/sh
# Falsifier for the cas-oci path-traversal defence (H-086).
#
# cas_oci_apply_layer must refuse a tar member whose name escapes the image
# root with "..".  normalize_rel in cas-oci.c rejects any ".." component, so
# a member named "../pwned" or "sub/../../pwned" makes the apply return a
# CAS error and create nothing.  Removing that rejection lets the member be
# applied as a child literally named "..", the vector a later export would
# follow out of its destination.
#
#   PASS (guard present): both members print "refused"; prints "survived".
#   FAIL (guard removed):  a member prints "ACCEPTED ..."; prints "ESCAPED".
#
# Runs the real cas-tar reader and cas-oci applier end to end over an
# in-memory ustar stream, under ASan/UBSan.  Linux and macOS.
#
# Usage: HARDEN/harness/oci_escape.sh [repo-root]
set -e

R="${1:-$(cd "$(dirname "$0")/../.." && pwd)}"
H="$R/HARDEN/harness"
W="$(mktemp -d)"
trap 'rm -rf "$W"' EXIT

cc -g -fsanitize=address,undefined -I "$R" -o "$W/build" \
   "$H/oci_escape_build.c" \
   "$R/cas-oci.c" "$R/cas-tar.c" "$R/cas-layer.c" "$R/cas-tree.c" \
   "$R/cas-gc.c" "$R/cas-pack.c" "$R/cas.c" "$R/cas-codec.c" \
   "$R/cas-imageset.c" "$R/cas-sign.c" \
   -D_DARWIN_C_SOURCE -D_DEFAULT_SOURCE

status=0
i=0
for name in "../pwned" "sub/../../pwned"; do
    i=$((i + 1))
    out="$("$W/build" "$W/depot-$i" "$name" 2>/dev/null || true)"
    case "$out" in
    *ACCEPTED*)
        echo "ESCAPED: apply accepted '$name' (finding present)"
        status=1
        ;;
    esac
done
[ "$status" -eq 0 ] && echo survived
exit "$status"

#!/bin/sh
# Falsifier for the cas-oci path-traversal defences (H-086 and H-103).
#
# cas_oci_apply_layer must refuse a tar member whose name escapes the image
# root with "..".  normalize_rel in cas-oci.c rejects any ".." component, so
# a member named "../pwned" or "sub/../../pwned" makes the apply return a
# CAS error and create nothing.  Removing that rejection lets the member be
# applied as a child literally named "..", the vector a later export would
# follow out of its destination (H-086).
#
# It must also refuse a symlink whose relative target climbs above the root:
# a link "a/b/link" with target "../../../etc" resolves outside the image, so
# symlink_escapes refuses it (H-103).  An absolute or in-root target is kept.
#
#   PASS (guards present): each case prints "refused"; prints "survived".
#   FAIL (a guard removed): a case prints "ACCEPTED ..."; prints "ESCAPED".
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
        echo "ESCAPED: apply accepted name '$name' (finding present)"
        status=1
        ;;
    esac
done

# A symlink whose relative target climbs above the root (H-103).
out="$("$W/build" "$W/depot-sym" "a/b/link" "../../../etc" 2>/dev/null || true)"
case "$out" in
*ACCEPTED*)
    echo "ESCAPED: apply accepted symlink target ../../../etc (finding present)"
    status=1
    ;;
esac

[ "$status" -eq 0 ] && echo survived
exit "$status"

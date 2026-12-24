#!/bin/sh
# Falsifier for castool export creating a symlink with an absolute (or
# otherwise escaping) target from an untrusted tree (H-059).
#
# A tree carries a symlink whose target is an absolute host path.  Export
# must refuse it, not create a link that points outside the destination.
#
#   PASS (finding absent / fixed): prints "survived"; export exits nonzero
#                                  and no link is created at <dest>/link.
#   FAIL (finding present):        export creates <dest>/link -> <target>.
#
# Usage: HARDEN/harness/export_symlink.sh [repo-root]
set -e

R="${1:-$(cd "$(dirname "$0")/../.." && pwd)}"
H="$R/HARDEN/harness"
W="$(mktemp -d)"
trap 'rm -rf "$W"' EXIT

cc -g -fsanitize=address,undefined -I "$R" -o "$W/build" \
   "$H/export_symlink_build.c" \
   "$R/cas.c" "$R/cas-tree.c" "$R/cas-pack.c" "$R/cas-codec.c" \
   "$R/cas-imageset.c" \
   -D_DARWIN_C_SOURCE -D_DEFAULT_SOURCE

make -C "$R" --no-print-directory castool >/dev/null

"$W/build" "$W/depot" /etc/passwd >/dev/null

mkdir -p "$W/depot/out"
"$R/castool" -d "$W/depot" export evil "$W/depot/out" >/dev/null 2>&1 || true

if [ -L "$W/depot/out/link" ]; then
    echo "ESCAPED: $W/depot/out/link -> $(readlink "$W/depot/out/link") created (finding present)"
    exit 1
fi
echo "survived"

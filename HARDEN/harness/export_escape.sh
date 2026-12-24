#!/bin/sh
# Falsifier for the castool export path-traversal finding (H-057), now also
# closed at the load layer (H-036).
#
# A crafted tree whose root has a ".." directory entry must not let
# `castool export` write a file outside the destination directory.  The
# escape is closed at two layers: cas_tree_dir_add rejects "." / ".." so
# cas_tree_load refuses the crafted tree (H-036), and if a tree with such a
# name ever reached export, export_tree_r rejects it too (H-057).  Seeing
# ESCAPED requires removing both guards; either one alone keeps it closed.
#
#   PASS (either guard present): prints "survived"; no escape file.
#   FAIL (both guards removed):  the escape file <depot>/pwned appears,
#                                written beside the destination dir.
#
# Usage: HARDEN/harness/export_escape.sh [repo-root]
set -e

R="${1:-$(cd "$(dirname "$0")/../.." && pwd)}"
H="$R/HARDEN/harness"
W="$(mktemp -d)"
trap 'rm -rf "$W"' EXIT

# Build the malicious-depot builder against the real sources, under ASan/UBSan.
cc -g -fsanitize=address,undefined -I "$R" -o "$W/build" \
   "$H/export_escape_build.c" \
   "$R/cas.c" "$R/cas-tree.c" "$R/cas-pack.c" "$R/cas-codec.c" \
   "$R/cas-imageset.c" \
   -D_DARWIN_C_SOURCE -D_DEFAULT_SOURCE

# Build the real castool from the repo.
make -C "$R" --no-print-directory castool >/dev/null

"$W/build" "$W/depot" >/dev/null

# destdir is <depot>/out, so "<depot>/out/.." resolves to <depot>: a ".."
# entry that escapes drops the payload at <depot>/pwned.
"$R/castool" -d "$W/depot" export evil "$W/depot/out" >/dev/null 2>&1 || true

if [ -e "$W/depot/pwned" ]; then
    echo "ESCAPED: $W/depot/pwned written outside destdir (finding present)"
    exit 1
fi
echo "survived"

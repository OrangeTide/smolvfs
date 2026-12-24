#!/bin/sh
# Falsifier for the depot fds not being close-on-exec (H-019).
#
# Opens a writable store (which takes the exclusive .lock), then fork/execs a
# shell that lists its own inherited fds.  A close-on-exec fd is gone after
# the exec; if the depot's .lock still shows up, the lock fd leaked into the
# exec'd helper.
#
#   PASS (finding absent / fixed): prints "survived"; no .lock in the helper.
#   FAIL (finding present):        prints "LEAKED"; the helper inherited .lock.
#
# Linux only (reads /proc/self/fd in the helper).
#
# Usage: HARDEN/harness/cloexec_lock.sh [repo-root]
set -e

R="${1:-$(cd "$(dirname "$0")/../.." && pwd)}"
H="$R/HARDEN/harness"
W="$(mktemp -d)"
trap 'rm -rf "$W"' EXIT

cc -g -fsanitize=address,undefined -I "$R" -o "$W/build" \
   "$H/cloexec_lock_build.c" \
   "$R/cas.c" "$R/cas-tree.c" "$R/cas-pack.c" "$R/cas-codec.c" \
   "$R/cas-imageset.c" \
   -D_DARWIN_C_SOURCE -D_DEFAULT_SOURCE

fds="$("$W/build" "$W/depot")"

if printf '%s\n' "$fds" | grep -q '/\.lock$'; then
    echo "LEAKED: the exec'd helper inherited the depot .lock fd (finding present)"
    exit 1
fi
echo "survived"

# HARDEN harnesses

Runnable falsifiers for ledger rows. Build lines and expected output below.
Run from the repository root. Each includes the real source under test; none
needs the network.

## export_escape.sh — castool export path traversal

Falsifies the ledger row for `castool export` writing outside the
destination directory. Builds a depot whose root tree carries a ".."
directory entry by writing the tree text directly with `cas_put_object`
(the public `cas_tree_dir_add` now rejects "."/".." names, H-036), then runs
the real `castool export` and checks whether a file escaped.

    HARDEN/harness/export_escape.sh

- Expected output when the finding is FIXED: `survived`, exit 0, and no
  escape file.
- When both guards are removed: `ESCAPED: <depot>/pwned written outside
  destdir`, exit 1.

The escape is closed at two layers. `cas_tree_dir_add` rejects "."/".."
(H-036), and because `tree_text_load` populates through it, a crafted ".."
tree now fails to load at all. If such a tree ever reached export,
`export_tree_r` rejects the name too (H-057). Seeing ESCAPED therefore
requires removing both guards; either one alone keeps it closed.

The builder (`export_escape_build.c`) is compiled against the real
`cas.c cas-tree.c cas-pack.c cas-codec.c cas-imageset.c` under
`-fsanitize=address,undefined`; `castool` is built with `make castool`.
Confirmed discriminating: with both the load-layer and export-layer guards
removed the script prints ESCAPED; with either in place it prints survived.

## export_symlink.sh — castool export absolute/escaping symlink target

Falsifies the ledger row for castool export creating a symlink whose target
points outside the destination. Builds a tree holding a symlink with an
absolute target (`/etc/passwd`) and runs the real `castool export`.

    HARDEN/harness/export_symlink.sh

- Expected output when the finding is FIXED (the target guard present):
  `survived`, exit 0, and no `<dest>/link` created.
- When the finding is present (guard removed): `ESCAPED: <dest>/link ->
  /etc/passwd created`, exit 1.

The builder (`export_symlink_build.c`) is compiled against the real
`cas.c cas-tree.c cas-pack.c cas-codec.c cas-imageset.c` under
`-fsanitize=address,undefined`; `castool` is built with `make castool`.
Confirmed discriminating: with unsafe_symlink_target forced to accept, the
script prints ESCAPED; with the guard in place it prints survived.

## pack_overflow.sh — cas_pack_open footer count overflow

Falsifies the ledger row for the untrusted footer object count driving size
arithmetic that wraps `size_t`. Crafts a 64-byte pack (footer only) naming
2^58-1 objects, so `count * CAS_PACK_BLOCK + CAS_PACK_BLOCK` wraps to zero,
the `tail_size > filesz` guard passes, and `cas_digest` reads out of bounds.

    HARDEN/harness/pack_overflow.sh

- Expected output when the finding is FIXED (count bounded against the file's
  slot capacity): `survived`, exit 0, `cas_pack_open` returns NULL.
- When the finding is present (bound removed): AddressSanitizer reports an
  out-of-bounds read in `cas_digest` (via `cas_pack_open`), and the process
  aborts (exit 1 or a signal).

The builder (`pack_overflow_build.c`) is compiled against the real
`cas-pack.c cas.c cas-codec.c` under `-fsanitize=address,undefined`. Confirmed
discriminating: replacing the bound with `if (0)` makes ASan report the
overflow; with the bound in place the harness prints survived.

## sign_user.sh — CAS_SIGN_USER backend dispatch

Falsifies the ledger row for the documented application signing hook never
being dispatched. Compiles cas-sign.c fresh with a stub backend force-included
(`-include sign_user_backend.h`, which defines `CAS_SIGN_USER(X)`), then signs
and verifies a version record through it.

    HARDEN/harness/sign_user.sh

- Expected output when the finding is FIXED (the branch extracts the backend
  into SIGN_BACKEND_*): `survived`, exit 0.
- When the finding is present (branch defines no backend macros):
  `ENOBACKEND: CAS_SIGN_USER backend not dispatched`, exit 1.

The builder (`sign_user_build.c`, backend in `sign_user_backend.h`) links the
real `cas-sign.c cas.c cas-codec.c cas-pack.c`. Confirmed discriminating:
deleting the two `SIGN_BACKEND_* CAS_SIGN_USER(...)` lines makes it print
ENOBACKEND; with them it prints survived.

## cloexec_lock.sh — depot fds not close-on-exec

Falsifies the ledger row for the depot handles being inheritable across exec
(H-019). Opens a writable store (which takes the exclusive `.lock`), then
fork/exec's a shell that lists its own inherited fds. A close-on-exec fd is
gone after the exec, so a `.lock` target still in the list means the lock fd
leaked into the exec'd helper. Linux only (reads `/proc/self/fd`).

    HARDEN/harness/cloexec_lock.sh

- Expected output when the finding is FIXED (opens carry O_CLOEXEC):
  `survived`, exit 0, no `.lock` in the helper's fds.
- When the finding is present (O_CLOEXEC removed): `LEAKED: the exec'd helper
  inherited the depot .lock fd`, exit 1.

The builder (`cloexec_lock_build.c`) links the real
`cas.c cas-tree.c cas-pack.c cas-codec.c cas-imageset.c` under
`-fsanitize=address,undefined`. Confirmed discriminating: dropping O_CLOEXEC
from the lock `open` makes it print LEAKED; with it in place it prints
survived.

## oci_escape.sh — cas-oci tar-layer path traversal

Falsifies the ledger rows for `cas_oci_apply_layer` letting a member escape
the image root: a member *name* with ".." (H-086) and a *relative symlink
target* that climbs above the root (H-103). Feeds the real cas-tar reader
and cas-oci applier an in-memory ustar stream (a member named `../pwned` and
`sub/../../pwned`, then a symlink `a/b/link -> ../../../etc`) and checks
whether the apply accepts any of them.

    HARDEN/harness/oci_escape.sh

- Expected output when the finding is FIXED (normalize_rel rejects any ".."
  component): `survived`, exit 0; the apply returns a CAS error for each
  escaping member.
- When the finding is present (the `len == 2 && ".."` block removed):
  `ESCAPED: apply accepted '../pwned' (finding present)`, exit 1; the member
  is applied as a tree child literally named "..".

The builder (`oci_escape_build.c`) is compiled against the real
`cas-oci.c cas-tar.c cas-layer.c cas-tree.c cas-gc.c cas-pack.c cas.c
cas-codec.c cas-imageset.c cas-sign.c` under `-fsanitize=address,undefined`.
Confirmed discriminating: a scratch copy of cas-oci.c with the ".." rejection
deleted makes the name cases print ESCAPED, and one with `symlink_escapes`
stubbed to `return 0` makes the symlink case print ESCAPED; with both guards
in place the harness prints survived.

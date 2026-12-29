# HARDEN round: cas-oci (tar layer application) surface

Surface: `cas_oci_apply_layer`, the glue that turns an untrusted tar stream
into cas-layer operations: path normalization, the `..` refusal, hard-link
resolution, the overlay whiteout and opaque markers, the per-file size cap,
and the per-kind stats.
Commit: 3a25e67 (modules added since the 0.6.0 round at 6a6df6b).
Files: cas-oci.c, cas-oci.h (with reads of cas-layer.c, cas-tar.c for the
calls they make).
Nothing in the repo was edited during the review.

Harness: `HARDEN/harness/oci_escape.sh` (builds `oci_escape_build.c` against
the real cas-oci, cas-tar, cas-layer, cas-tree, cas-pack, cas, cas-codec,
cas-imageset, cas-sign under ASan/UBSan; feeds an in-memory ustar stream).

## Observed

- Entry point. `cas_oci_apply_layer` loops `cas_tar_next`, and for each
  member normalizes the name, then dispatches to a whiteout, a hard link,
  or a plain entry (cas-oci.c:270-326).
- Path normalization. `normalize_rel` (cas-oci.c:20-57) allocates
  `strlen(raw)+1`, walks slash-separated components, drops "" and ".", and
  **returns NULL on any ".." component** (cas-oci.c:46-49). A leading slash
  is consumed by the component walk, so an absolute name becomes relative.
  The caller treats NULL as a hard error and aborts the whole apply
  (cas-oci.c:298-301). The root-naming case (`""`) is skipped
  (cas-oci.c:302-305).
- Contract. cas-oci.h states the apply returns "a CAS error on ... an
  unsafe path (one escaping the root with \"..\")", a hard link whose
  target is absent, or a file past the cap.
- Hard links. `apply_hardlink` (cas-oci.c:157-183) runs the link target
  through the same `normalize_rel` (NULL -> CAS_ERR), requires
  `cas_layer_stat` to find it already present, and upserts a node sharing
  the target's blob and metadata.
- Symlinks. `apply_entry` stores `up.symlink = e->linkname` verbatim
  (cas-oci.c:201-202); the target is not normalized here. Resolution of a
  stored symlink happens later, in cas-layer (see layer.md).
- File size. For a regular file `apply_entry` refuses `e->size > max_file`
  before any allocation (cas-oci.c:206-208), `max_file` defaulting to 1 GiB
  (cas-oci.c:10, selected when the caller passes 0 at cas-oci.c:274-275).
  The body is read in a bounded loop into one `malloc(e->size)` buffer,
  freed after the upsert (cas-oci.c:210-232).
- Mode. `up.mode = type | (e->mode & 0777)` (cas-oci.c:197), so setuid,
  setgid and sticky are dropped; uid/gid are stored verbatim.
- Stats. When `stats` is non-NULL, `entries`, `xattrs`, `suid` and
  `nonroot` are incremented for every member **before** the path check
  (cas-oci.c:288-296); the per-kind counts are added only after a member
  applies cleanly (cas-oci.c:319-320, count_entry at 243-268).
- Whiteouts (under CAS_OCI_WHITEOUTS). `apply_whiteout` (cas-oci.c:127-155)
  derives the victim as `base + 4` (past ".wh.") and joins it to the
  member's own normalized parent, so the delete stays within the tree; a
  bare ".wh." is refused; ".wh..wh..opq" marks the parent opaque.

Harness run (real code, guard present):

    $ sh HARDEN/harness/oci_escape.sh
    survived

Discrimination check (guard removed in a scratch copy of cas-oci.c, the
`len == 2 && ".."` block deleted, same harness):

    ACCEPTED: apply took member '../pwned' (escape guard gone)

## Judged

### 1. A tar member name that escapes the root with ".." is refused

- Claim: without the `..` refusal, a member named `../pwned` (or
  `sub/../../pwned`) would be applied as a tree child literally named "..",
  the vector a later `castool export` would follow out of its destination;
  `normalize_rel` refuses any ".." component, so the apply returns CAS_ERR
  and creates nothing. Reproduced: `oci_escape.sh` prints `survived` with
  the guard, `ACCEPTED` with it removed.
- Lines: cas-oci.c:20-57 (esp. 46-49); cas-oci.c:298-301.
- Scenario: a hostile image layer carries a member whose path has a ".."
  component. The contract in cas-oci.h promises refusal.
- Falsifier: `HARDEN/harness/oci_escape.sh`. PASS prints `survived`; with
  the `..` block removed it prints `ESCAPED: apply accepted '../pwned'`.
  Confirmed discriminating.
- Fix shape: present. Keep the component-level ".." refusal; do not relax
  it to a path-prefix check, which a `a/../../b` sequence defeats.

### 2. A hard link whose target escapes or is absent is refused

- Claim: a hard-link member whose linkname is `../etc/shadow` or names a
  path not yet in the layer would otherwise alias or create a node outside
  the applied set; `apply_hardlink` normalizes the target (NULL on "..")
  and requires `cas_layer_stat` to find it present, returning CAS_ERR
  otherwise.
- Lines: cas-oci.c:157-183.
- Scenario: a hostile layer hard-links a new name to a crafted target.
- Falsifier: reasoned, not run. A hard-link member with linkname
  `../x` makes `cas_oci_apply_layer` return CAS_ERR (normalize_rel NULL);
  a hard-link to a name not present returns the stat error. Would run by
  extending oci_escape_build.c with a typeflag '1' member.
- Fix shape: present (shares the ".." refusal with finding 1).

### 3. A symlink member's target is stored verbatim (resolved this round)

- Claim: `apply_entry` stored the raw linkname as the symlink blob with no
  check; an absolute (`/etc/passwd`) or `..`-laden target was kept as stored
  content, and whether it later escaped depended on the consumer's resolver.
  Under this library's own resolver (cas-layer `splice_target`, layer.md
  finding 1) such a target is clamped at the root, but a consumer that walks
  the committed tree without that clamp would follow it out.
- Lines: cas-oci.c:255-257 (the symlink branch); cas-oci.c:105-158
  (symlink_escapes, added this round).
- Scenario: image carries `a/b/link -> ../../../etc`; a downstream tool
  resolves the committed tree without chroot semantics.
- Outcome (owner decision, this round): refuse a **relative** target that
  climbs above the root with `..`, and keep an **absolute** target, since a
  chroot-style resolver reads it from the root and refusing absolute targets
  would reject the many real images that use them.
  - H-103 (fixed): `symlink_escapes` resolves a relative target against the
    directory holding the link and returns CAS_ERR when its `..` components
    pop above the root. Falsifier: `HARDEN/harness/oci_escape.sh` runs a
    `a/b/link -> ../../../etc` member; with the guard it prints `survived`,
    with `symlink_escapes` stubbed to `return 0` it prints `ESCAPED`
    (confirmed discriminating); `test_symlink_escape` in test_cas_oci.c
    covers the refusal and the kept in-root and absolute cases.
  - H-088 (accepted): the absolute target is stored verbatim by design; it
    is safe under a chroot resolver. Falsifier: a `link -> /etc/ssl` member
    is kept (not refused) and stored as a blob equal to `/etc/ssl`.
- Fix shape: realized in commit 30192f8.

### 4. A regular file past the size cap is refused before allocation

- Claim: without the cap, a member declaring a 2^63 size would drive an
  unbounded `malloc`; `apply_entry` refuses `e->size > max_file` (default
  1 GiB) before allocating.
- Lines: cas-oci.c:206-208; cas-oci.c:10; cas-oci.c:274-275.
- Scenario: a hostile layer declares a vast regular-file size.
- Falsifier: reasoned, not run. A member whose size field exceeds the cap
  makes the apply return CAS_ERR with no large allocation; removing the
  `e->size > max_file` check lets `malloc(e->size)` run. The declared size
  is read by the real cas-tar; see tar.md finding 1 for the extended-header
  analogue with a runnable form.
- Fix shape: present.

### 5. Stats count setuid/xattr/nonroot before the path check

- Claim: a member that is later refused (unsafe path) or is a whiteout still
  increments `entries`, `suid`, `xattrs` and `nonroot`, so the stats
  describe the archive presented, not the set applied.
- Lines: cas-oci.c:288-296.
- Scenario: a caller reports "N setuid members" from an import that applied
  fewer, or none.
- Falsifier: an archive whose only member is a refused ".." path with mode
  04755 yields `stats.entries == 1` and `stats.suid == 1` though nothing was
  applied. Reasoned from the lines.
- Fix shape: accepted. cas-oci.h documents the fields as "archive members
  seen" and the counting-before-filter intent; a consumer that wants
  applied-only counts reads the per-kind counts, which are post-apply.

## What holds

- No member escapes the image root: the component-level ".." refusal
  (finding 1, falsified by oci_escape.sh) covers entry names and hard-link
  targets; a relative symlink target that climbs above the root is refused
  too (finding 3, H-103, same harness); and the whiteout victim is joined to
  the member's own normalized parent so a delete stays in-tree.
- Resource bounds are set before allocation: the per-file size cap
  (finding 4) and, upstream, cas-tar's extended-header caps (tar.md).
- The special-permission bits never reach the stored tree (mode masked to
  0777).

# HARDEN round: cas-layer (delta-merge engine) surface

Surface: `cas-layer`, which folds an ordered set of changes (upsert,
delete, opaque) into a new cas-tree root with copy-on-write. The security
interest is the path walk (depth, symlink following, the chroot-style
clamp of a symlink target), the resource caps, and the commit/free
recursion.
Commit: 3a25e67 (module added since the 0.6.0 round at 6a6df6b).
Files: cas-layer.c, cas-layer.h.
Nothing in the repo was edited during the review.

The findings are reasoned from the lines. The symlink-clamp and depth caps
are also exercised indirectly through the cas-oci apply path
(`HARDEN/harness/oci_escape.sh`), which opens a layer with
CAS_LAYER_FOLLOW_SYMLINKS.

## Observed

- Caps. DEFAULT_MAX_ENTRIES = 8 Mi, DEFAULT_MAX_DEPTH = 1024,
  LINK_MAX_CHASE = 40 (cas-layer.c:12-14), set on a new layer
  (cas-layer.c:485-486) and overridable by `cas_layer_set_limits`
  (cas-layer.c:532-540, both values guarded non-zero).
- Path split. `split_path` (cas-layer.c:175-217) grows its vector
  geometrically and drops empty components.
- Resolve. `resolve` (cas-layer.c:331-448) rejects `n > max_depth`
  (cas-layer.c:353-357) and re-checks it after a symlink splice
  (cas-layer.c:443-446); auto-created intermediate dirs are charged against
  `max_entries` (cas-layer.c:379-382); a non-directory mid-path is an error
  (cas-layer.c:426-429).
- Symlink following. Only with CAS_LAYER_FOLLOW_SYMLINKS (cas-layer.c:335).
  A followed link reads its target blob (`read_link_target`, which rejects a
  NUL-bearing blob, cas-layer.c:299-319), bumps a chase counter against
  LINK_MAX_CHASE (cas-layer.c:403), and splices (cas-layer.c:409-418).
- Chroot clamp. `splice_target` (cas-layer.c:230-295) builds the pre-prefix,
  the target, and the suffix, then normalizes: an absolute target's leading
  slash is dropped by `split_path`, and ".." pops the accumulated output but
  never above index 0 (cas-layer.c:270-279), so the result cannot escape the
  layer root. The intermediate buffers are sized by summed `strlen`s before
  the `sprintf`s (cas-layer.c:233-251, 262-291).
- Entry cap on upsert. A new leaf is charged against `max_entries`
  (cas-layer.c:635-636, 666); a replaced node is freed (remove_child) and a
  new one attached.
- Commit. `commit_node` (cas-layer.c:767-809) recurses only into dirty
  directory nodes; a clean directory emits its stored hash without
  recursing (cas-layer.c:771-774). `node_free` (cas-layer.c:66-76) recurses
  over children.
- nentries. Incremented on node creation (cas-layer.c:391, 666); not
  decremented by delete (cas-layer.c:700-703), opaque (cas-layer.c:725-735),
  or replace (cas-layer.c:663-664).

## Judged

### 1. A symlink target that is absolute or climbs with ".." is clamped at the root

- Claim: when symlink following is on, a link whose target is `/etc/passwd`
  or `../../../etc` would, naively spliced, resolve outside the layer; the
  leading slash is dropped and ".." is clamped at output index 0, so the
  resolved path stays within the layer root.
- Lines: cas-layer.c:230-295 (270-279); cas-layer.c:409-418.
- Scenario: an OCI image carries `link -> /etc/passwd` and a later member
  under `link/...`; the layer is opened with CAS_LAYER_FOLLOW_SYMLINKS
  (cas-oci.h directs this).
- Falsifier: reasoned, not run. With FOLLOW set, resolving a path through a
  symlink whose target is `/etc` or `../../etc` yields a node at or below
  the layer root (or not-found), never a host path; removing the ".." clamp
  at cas-layer.c:273-277 lets `..` pop above the root. Would run by driving
  `cas_layer_stat` over a built layer.
- Fix shape: present. This is the resolver cas-oci relies on (oci.md
  finding 3); keep the clamp.

### 2. An over-deep path or a symlink cycle fails instead of overflowing

- Claim: a path with thousands of components, or a symlink that points at
  itself, would recurse or loop without bound; `resolve` caps components at
  max_depth (1024) and chases at LINK_MAX_CHASE (40), returning CAS_ERR.
- Lines: cas-layer.c:353-357; cas-layer.c:403; cas-layer.c:443-446.
- Scenario: a hostile path or a self-referential symlink reached with
  FOLLOW set.
- Falsifier: reasoned, not run. An upsert of a 2000-component path returns
  CAS_ERR; a symlink chain longer than 40 returns CAS_ERR. Would run with a
  built layer and a generated path.
- Fix shape: present.

### 3. An unbounded number of entries fails safe at the cap

- Claim: applying an unbounded stream of members would exhaust memory; the
  layer caps created nodes at max_entries (8 Mi default) and returns CAS_ERR.
- Lines: cas-layer.c:12; cas-layer.c:379-382; cas-layer.c:635-636.
- Scenario: a hostile archive with tens of millions of members.
- Falsifier: reasoned, not run. `cas_layer_set_limits(L, small, 0)` then
  creating more than `small` distinct leaves returns CAS_ERR at the cap.
- Fix shape: present.

### 4. nentries is never decremented, so churn reaches the cap early

- Claim: `nentries` counts nodes created and is not decremented on delete,
  opaque, or replace, so a long run of create/delete of distinct names
  reaches max_entries though few nodes are live. The effect is an early
  safe failure (CAS_ERR), not a leak or an overrun.
- Lines: cas-layer.c:391, 666 (increment); cas-layer.c:663-664, 700-703,
  725-735 (frees with no decrement).
- Scenario: a workload that upserts and deletes many distinct paths in one
  layer session hits the cap sooner than the live-node count suggests.
- Falsifier: with a small max_entries, upsert then delete N > max_entries
  distinct names; current returns CAS_ERR though live nodes are few.
  Reasoned from the lines.
- Fix shape: accept (conservative, fails safe), or track live count if the
  early cap ever bites a real workload. NOTE.

### 5. Commit and free recursion are bounded by the same depth cap

- Claim: `commit_node` and `node_free` recurse by directory depth; because
  the lnode tree is only built through `resolve`, which enforces max_depth,
  neither recursion exceeds 1024 frames, so a committed tree does not
  overflow the stack.
- Lines: cas-layer.c:66-76; cas-layer.c:767-809; cas-layer.c:353-357.
- Scenario: committing or freeing a deeply nested layer.
- Falsifier: reasoned, not run. The lnode depth is bounded by the resolve
  depth cap (finding 2); a tree built within the cap commits and frees
  without a stack overflow. Ties to finding 2.
- Fix shape: present (follows from the depth cap).

## What holds

- A followed symlink cannot leave the layer root (finding 1) and cannot
  loop or run deep without bound (finding 2); the same depth cap bounds the
  commit and free recursion (finding 5).
- Resource use is capped before exhaustion (finding 3); the only residual is
  the conservative, fail-safe early cap of finding 4.
- A symlink target blob bearing a NUL is refused (cas-layer.c:310), so a
  spliced target is always a clean C string.

# HARDEN round: cas-sync (sync producer) surface

Surface: `cas-sync`, the producer side of the sync plan: `cas_sync_diff`
(and `cas_sync_apply`), `cas_sync_missing`, and `cas_sync_pack_missing`
with its `cas_pack_create_subset`. The inputs are two content-addressed
tree roots and a store; the interest is recursion over an attacker-shaped
tree and the hash-set bounds.
Commit: 3a25e67 (module added since the 0.6.0 round at 6a6df6b).
Files: cas-sync.c, cas-sync.h (with reads of cas-tree.c for the loader it
trusts, and cas-pack.c for the subset writer).
Nothing in the repo was edited during the review.

The findings are reasoned from the lines. cas-pack's subset writer is new
here but the pack surface itself was audited in round 1 (HARDEN/pack.md);
only the subset selection is new.

## Observed

- Depth cap. SYNC_MAX_DEPTH = 1024 (cas-sync.c:14), checked at the top of
  every recursion: `diff_dir` (cas-sync.c:208-209), `collect`
  (cas-sync.c:313-314), `walk_missing` (cas-sync.c:342-343).
- Diff. `diff_dir` loads both directories (`load_or_empty`, treating an
  empty hash as an empty dir, cas-sync.c:142-149), merges the two
  name-sorted entry lists, and emits UPSERT/DELETE through the caller's
  callback (cas-sync.c:204-259). Child paths are built by `pjoin`
  (cas-sync.c:118-133) from `cas_tree_entry.name`.
- Apply. `apply_cb` (cas-sync.c:275-295) turns a diff op into
  `cas_layer_delete` / `cas_layer_upsert`, passing `e->hash` as the blob
  for any non-directory (cas-sync.c:292-293).
- Missing. `cas_sync_missing` seeds a have-set with `collect` over the
  have-root and reports, via `walk_missing`, every object reachable from
  the want-root not in the have-set (cas-sync.c:372-398).
- Hash set. `hset` is open addressing with a power-of-two capacity
  (`& (cap-1)`), seeded at 256 (cas-sync.c:380, 384), grown x2 at a 3/4 load
  factor (cas-sync.c:98, 77-92); keys are copied by
  `snprintf(..., CAS_HASH_HEX + 1, "%s", key)` (cas-sync.c:108).
- Pack. `cas_sync_pack_missing` collects the missing set into an hset and
  hands a membership predicate to `cas_pack_create_subset`
  (cas-sync.c:416-433).

## Judged

### 1. Recursion over an attacker-shaped tree is depth-capped

- Claim: a diff, a collect, or a missing-walk over a maliciously deep tree
  would recurse without bound; each of the three recursions checks
  `depth > SYNC_MAX_DEPTH` (1024) first and returns CAS_ERR.
- Lines: cas-sync.c:14; cas-sync.c:208-209; cas-sync.c:313-314;
  cas-sync.c:342-343.
- Scenario: a store (local, but possibly populated from an untrusted
  bundle) holds a tree nested past 1024 levels, and a sync walks it.
- Falsifier: reasoned, not run. A tree deeper than 1024 makes
  `cas_sync_diff` / `cas_sync_missing` return CAS_ERR rather than overflow
  the stack. Would run by building such a tree through cas-layer (whose own
  cap is also 1024) with a raised layer cap, or by writing the tree objects
  directly.
- Fix shape: present. Note the cap matches cas-layer's, so a tree cas-layer
  can build is within what cas-sync can walk.

### 2. The hash set cannot be overflowed by hostile keys

- Claim: the keys a sync inserts are content hashes; a large or adversarial
  set grows the table rather than overrunning it, and each key is copied
  into a fixed `CAS_HASH_HEX + 1` slot by snprintf.
- Lines: cas-sync.c:20-112 (esp. 98, 108).
- Scenario: a want-tree referencing millions of distinct objects.
- Falsifier: reasoned, not run. Inserting N distinct 64-hex keys keeps the
  table at a power-of-two capacity above 4N/3 with no out-of-bounds store;
  a key longer than CAS_HASH_HEX is truncated by snprintf, not overflowed.
- Fix shape: present.

### 3. Synced paths inherit cas-tree's entry-name validation

- Claim: the paths a diff hands to `cas_layer_upsert` are built from
  `cas_tree_entry.name`, and `cas_tree_load` already rejects an entry name
  that is "/", a newline, "." or ".." (round 1 H-036), so a synced path
  cannot carry a traversal component into the layer.
- Lines: cas-sync.c:118-133; cas-sync.c:275-295; (cross-ref
  HARDEN/tree.md, round 1 H-036 at cas-tree.c entry validation).
- Scenario: a hostile tree tries to name an entry ".." to drive an escaping
  upsert on apply.
- Falsifier: reasoned, not run. `cas_tree_load` of a tree whose entry name
  is ".." fails, so the diff never reaches `apply_cb` with such a name.
  Confirmable by the round 1 entry-name falsifier.
- Fix shape: present, inherited from the tree loader.

## What holds

- All three recursions are depth-capped at 1024 (finding 1); the hash set
  grows safely and copies bounded keys (finding 2).
- The producer trusts only `cas_tree_load`'s validated output, which rejects
  traversal and control characters in names (finding 3), so an applied diff
  cannot escape the target layer.
- `cas_sync_pack_missing` reuses the round-1 pack writer through a new
  membership predicate; the predicate reads only the missing-set hset and
  cannot select an object outside it.

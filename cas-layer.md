# cas-layer: Filesystem Delta Merge

A working-tree builder that folds an ordered set of filesystem changes
into a cas-tree root.  A change creates or replaces an entry, removes
one, or marks a directory so that entries inherited from a lower layer
stop showing through.  Applying the changes produces a new immutable
tree whose unchanged subtrees are shared with the base by content hash.

This is the overlay-merge primitive underneath an OCI image import, but
nothing in it is specific to containers.  An OCI layer stack is one
producer of deltas.  A configuration overlay, an asset set, and a
version-control fast-forward are others.

## Terminology

The merge model comes from union and overlay filesystems (AUFS,
OverlayFS), where a stack of layers combines into one view.  Three terms
from that world appear throughout, because the OCI image format inherits
them and the general primitive needs the same ideas.

A **layer** is one set of changes applied on top of what is below it.
Layers are ordered, and a higher layer wins where two touch the same
path.

A **whiteout** is a change that deletes a path a lower layer provides.
It is not a file, it is a record that says "from here up, this name is
gone."  Deleting in a layered model cannot just omit the file, because
the lower layer still has it, so the deletion has to be stated.

An **opaque directory** is a directory marked so that none of the
entries a lower layer put in it show through; only the entries this
layer places there are visible.  It is the difference between "add my
files to whatever was already here," which is the default, and "replace
the contents of this directory wholesale."

The tar-based layer formats, OCI among them, cannot carry a delete or an
opaque operation directly, because a tar stream is a list of files.
They encode the two markers as specially named entries instead: a
regular tar entry named `.wh.NAME` in a directory is a whiteout of
`NAME`, and an entry named `.wh..wh..opq` marks its directory opaque.
cas-layer takes these as first-class operations, `cas_layer_delete` and
`cas_layer_opaque`; only the `cas-oci` adapter knows the `.wh.`
spelling.

## Position in the stack

```
cas-oci     cas-tar     tree_diff      (producers of deltas)
    \          |           /
     \         |          /
            cas-layer                  (this: apply deltas -> a root)
               |
            cas-tree                   (immutable trees, refs, log, gc)
               |
              cas                      (content-addressed objects)
```

cas-layer sits directly on cas-tree.  It reads directory objects to
populate a base, and writes directory objects on commit.  It never
holds file contents, only their hashes, so memory is bounded by the
directory structure a session touches, not by the data.

The design keeps one invariant from the rest of smolvfs: **snapshots are
the data model, deltas are transient.**  A cas-tree root is a snapshot.
A delta is a sequence of calls between `cas_layer_begin` and
`cas_layer_commit`, not a stored object.  There is no on-disk "layer"
or "changeset" type to version, garbage-collect, or verify.  Sync
between two roots is a separate concern: `cas_sync_pack_missing` writes
a pack of the objects one root has and another lacks, which a peer
imports with `cas_pack_import`.  That pack is transport-agnostic;
`examples/cas-sync-pull.c` ships one between two filesystem depots.

## Use cases

- **OCI / Docker import.**  Decode each layer tarball into upsert and
  delete calls, in layer order, and commit to a per-architecture root.
  This is the `cas-oci` adapter; cas-layer is the engine it drives.
- **Configuration overlays.**  A base config tree, an environment
  overlay, and a local overlay apply in order, last writer wins.  The
  result is a signed, versioned root with history in the cas-tree log.
- **Asset delivery.**  Publish an updated asset set as a delta against
  the last root.  Unchanged assets are shared by hash, so a client
  that already holds the old root fetches only the changed objects.
- **Version-control fast-forward.**  Apply a diff between two trees as a
  single layer.  cas-layer handles the linear, conflict-free case; it
  is deliberately not a three-way merge engine (see Non-goals).

## The model

A `cas_layer` is an in-progress merge.  Open it empty or from an
existing root, apply changes, and commit to a root hash:

```c
struct cas_layer *L = cas_layer_open(ct, base_root, 0);
cas_layer_begin(L);
cas_layer_upsert(L, "etc/motd", &ent);
cas_layer_delete(L, "etc/old.conf");
char root[CAS_HASH_HEX + 1];
cas_layer_commit(L, root);
cas_layer_free(L);
```

An entry carries metadata and content.  The mode is preserved verbatim:
policy such as dropping setuid or remapping owner ids belongs to the
producer, applied before the call, not to the primitive.

```c
struct cas_layer_ent {
    int      mode;                  /* CAS_TREE_S_* type | permission bits */
    int      uid, gid;
    int64_t  mtime_s;
    int32_t  mtime_ns;
    /* content, by exactly one of: */
    const char *blob;               /* hash of an already-stored blob */
    const void *data;               /* raw bytes, stored by the call */
    size_t      datalen;
    const char *symlink;            /* target text, for an IFLNK */
    unsigned    devmajor, devminor; /* for IFCHR / IFBLK */
};
```

A char or block device encodes its "major:minor" the way cas-tree's
special-file convention specifies; the producer passes the numbers, not
the encoding.

## Interface

### Lifecycle

```c
#define CAS_LAYER_FOLLOW_SYMLINKS 0x1

struct cas_layer *cas_layer_new(struct cas_tree *ct, int flags);
struct cas_layer *cas_layer_open(struct cas_tree *ct,
                                 const char *root_hash, int flags);
void              cas_layer_free(struct cas_layer *L);
```

`new` starts from an empty tree, `open` from an existing root.
`CAS_LAYER_FOLLOW_SYMLINKS` resolves symlinks in intermediate path
components, so a link laid down by an earlier change redirects where a
later change lands.  An OCI import needs this; a configuration or
version-control producer wants literal path semantics and leaves it
off.  The flag governs only the mutable working tree walked here; the
committed-tree resolver (`cas_tree_resolve`) is a separate walker and is
unaffected.

### Layers

```c
void cas_layer_begin(struct cas_layer *L);
```

Marks the start of a layer, which exists only so an opaque directory
knows what to drop.  Entries added since the current `begin` are the
layer's own; everything else is inherited from the base or from earlier
layers.  A flat delta calls `begin` once.  An N-layer OCI image calls it
before each layer.

### Mutation

```c
int cas_layer_upsert(struct cas_layer *L, const char *path,
                     const struct cas_layer_ent *e);
int cas_layer_delete(struct cas_layer *L, const char *path);
int cas_layer_opaque(struct cas_layer *L, const char *path);
```

`upsert` creates or replaces the entry at `path`, creating missing
parent directories as needed.  One case merges rather than replaces: an
upsert of a directory over an existing directory keeps the existing
children and updates the directory's own metadata.  Every other
combination replaces outright, including a file over a directory.

`delete` removes the entry at `path` if present and is not an error when
it is absent (it is a whiteout, which may name something no layer here
created).

`opaque` drops every entry in the directory at `path` that was inherited
rather than re-added by the current layer.  It generalizes the
opaque-directory marker (see Terminology).

### Read-back

```c
int cas_layer_stat(struct cas_layer *L, const char *path,
                   struct cas_layer_ent *out);
```

Reads the current entry at `path` from the working tree.  A producer
needs this to resolve a reference before writing it: a hard link, for
example, is not a distinct operation.  The producer stats the link
target, then upserts the new path with the target's blob hash and mode,
and CAS dedup does the rest.

### Commit

```c
int cas_layer_commit(struct cas_layer *L, char root_out[CAS_HASH_HEX + 1]);
```

Serializes the working tree to cas-tree directory objects and returns
the root hash.  A subtree untouched since the base keeps its hash and is
not rewritten.

### Limits

Structural limits (total entries, path depth) are enforced here and set
through an options struct at open time.  File-size and total-unpacked
caps are not: cas-layer never sees file bytes, only hashes, so those
caps belong to the producer that reads the source.

## Mapping an OCI layer onto the interface

The `cas-oci` adapter is a thin driver.  Each tar entry becomes one
call, which is exactly the set of cases in the current joci importer:

| tar entry          | cas-layer call                                        |
|--------------------|-------------------------------------------------------|
| `'0'`/`0` regular  | `upsert(path, {IFREG\|perm, data=bytes})`             |
| `'5'` directory    | `upsert(path, {IFDIR\|perm})` (merges if a dir exists)|
| `'2'` symlink      | `upsert(path, {IFLNK, symlink=target})`               |
| `'1'` hard link    | `stat(target)` then `upsert(path, {mode, blob=hash})` |
| `'3'`/`'4'` device | `upsert(path, {IFCHR/IFBLK, devmajor, devminor})`     |
| `'6'`/`'s'` fifo/sock | `upsert(path, {IFIFO/IFSOCK})`                     |
| `.wh.NAME`         | `delete(dir/NAME)`                                     |
| `.wh..wh..opq`     | `opaque(dir)`                                         |

The adapter calls `begin` before each layer so opaque markers resolve
against the right inherited set.  Container policy that joci bakes in
today (masking setuid/setgid/sticky, counting non-root entries) moves
into the adapter, one step before the upsert, leaving the primitive
policy-free.

## Base load

The design target is **lazy with copy-on-write**.  It is the only option
that scales to a large base, and scaling to a large base is the whole
reason to generalize past OCI, so it is where the design points.  Eager
loading is kept in view only as a bring-up aid; the detail below is so
the fallback is understood, not so the choice is reopened.

The question concerns only how `cas_layer_open` brings an existing root
into the working tree.  It does not affect OCI import, which starts from
an empty tree with `cas_layer_new` and replays every layer, so for OCI
the two are identical.

One clarification narrows the stakes.  Storage is shared either way.
Directory objects are content-addressed, so re-storing an unchanged
directory on commit re-hashes to the same address and the write is a
no-op against an object that already exists.  Neither option duplicates
stored data.  The difference is in CPU, I/O, and memory, and whether
they scale with the whole tree or only the part a session touches.

### Lazy with copy-on-write (the design)

`open` records the root hash and loads nothing.  A directory is faulted
into nodes only when a call walks a path through it; an untouched
subtree stays a bare hash.  `commit` writes only directories that were
loaded and modified, and emits every untouched subtree by its existing
hash without a load.

- Open, commit, and memory scale with the touched paths, not the tree.
  A one-file delta against a million-file tree loads only the
  directories on that one path.  Structural sharing is explicit: an
  untouched subtree's hash is reused directly.
- It costs a loaded/unloaded state on directory nodes and a dirty flag,
  and every traversal must fault a directory in before reading its
  children.  `opaque` faults in the one directory it clears, which is
  bounded and fine.
- It is not a novel risk in this codebase.  `cas-omap` already works
  this way at page granularity: pages load lazily on first access, a
  dirty flag drives what `store` writes, and unchanged pages are shared
  by hash across snapshots.  The same shape applies here with a
  directory in place of a page.  The node structure carries a per-node
  hash in joci today, so "an unloaded subtree, by hash" is a natural
  node state, with children faulted in on first access.

### Eager (a bring-up fallback)

`open` loads the entire tree into nodes up front; `commit` re-serializes
all of it.

- A directory node is always fully present, so `stat`, `upsert`,
  `delete`, `opaque`, and the symlink walk read children directly with
  no fault-in path.  That makes it the quickest way to get a correct
  end-to-end system standing, against which the lazy path can be checked.
- But open, commit, and resident memory all scale with the total tree,
  not the delta.  Changing one file in a 300,000-path rootfs loads and
  re-hashes every directory in it.  In production that cost recurs on
  every incremental update, which is exactly what the generalization
  exists to avoid.

### Plan

Build the lazy path.  If it causes trouble during bring-up, stand up
eager `open` first to verify the rest of the system end to end, then
return to lazy.  The two commit identical roots for the same inputs,
since they differ only in what they load and rewrite and not in the
result, so eager doubles as a differential oracle for the lazy path
under test.  Eager is a scaffold for getting there, never the
destination.

## Caching the base load

Lazy loading raises the question of whether repeated base loads should
be cached.  The short answer is that a dedicated cache is probably not
needed, and where it might be, immutability keeps the safe form of it
narrow and simple.

Within one `cas_layer` session each directory is faulted in at most
once; the materialized nodes are the session's cache.  Underneath, a
directory object is read through an mmap (`cas_open`), so the operating
system's page cache already keeps hot directory objects resident and
shares them across sessions, across processes, and between runs for as
long as they stay in memory.  A long-lived process that applies many
small deltas therefore re-reads little; it mostly re-parses.

If profiling ever shows that directory *parsing*, decoding the text or
htree form into entries, rather than I/O is the hot cost in such a
process, the remedy is a small in-process cache keyed by the directory's
content hash and returning the parsed entry list.  Three properties keep
it safe:

- **It is coherent by construction.**  The key is a content hash, which
  maps to one fixed set of bytes forever.  A cached parse cannot go
  stale, and a wrong key cannot return another directory's contents.
  There is no invalidation problem.
- **It is read-only and holds no uncommitted state.**  It caches parsed
  base directories, never the mutable working tree.  Nothing a caller
  has not yet committed lives in it, so an abandoned or crashed
  `cas_layer` loses nothing and corrupts nothing.
- **It is owned by one process.**  A bounded LRU inside the process that
  opens the layers.  No sharing across processes, no locking, no shared
  memory.

Two tempting extensions are deliberately out of scope.  A cache shared
between processes is a hard concurrency problem and buys little, because
the depot files plus the OS page cache already share the underlying
object bytes across processes.  A bespoke persistent cache that survives
a restart is redundant for the same reason: the depot is the persistent
store and the page cache already warms it.  Reusing a parse cache across
runs is possible with careful versioning and validation, but it
duplicates work the system already does, so it waits for evidence that
it earns its complexity.

In short: rely on the per-session node materialization and the OS page
cache first, add a single-owner, read-only, hash-keyed parse cache only
if measurement calls for it, and do not build a shared or cross-run
cache without a concrete reason.

## Relationship to cas_tree_resolve

cas-tree already resolves a path against a committed, immutable tree
(`cas_tree_resolve`, with chroot-style symlink handling).  cas-layer's
internal walk is its sibling over the mutable working tree: same path
rules, different representation.  They may share a component splitter but
not the body.  The producer side of sync, a `tree_diff` that walks two
committed roots and emits `upsert`/`delete` calls, is built on
`cas_tree_resolve` and `cas_tree_load`, and feeds this interface without
changing it.

## Three-way merge: what it would take

cas-layer applies a linear, last-writer-wins order, which is enough for
OCI layers (totally ordered) and for configuration overlays (ordered by
the operator).  Three-way merge is a different problem.  It is worth
walking through, both to see why it sits above storage and to see which
pieces smolvfs would genuinely contribute if it were ever built
elsewhere.

**The problem.**  Two roots X and Y both descend from a common base B,
and each carries its own changes.  A three-way merge produces a root M
that contains both sets of changes and flags a conflict wherever X and Y
changed the same thing in incompatible ways.  The three ways are B, X,
and Y: the base is what tells the merge whether a difference between X
and Y is a change one side made, which is taken, or a change both made,
which must be reconciled.

**The tree-level algorithm.**  Walk B, X, and Y together from the root,
and at each entry compare the three hashes:

- X's hash equals B's: only Y changed this path, so take Y's.
- Y's hash equals B's: only X changed it, so take X's.
- X's and Y's hashes are equal: both made the same change, so take
  either.
- all three differ: a conflict at this path.

Where only one side's subtree hash differs from B, the whole subtree is
taken from that side with no descent.  Content addressing turns "did
this subtree change" into a single hash comparison, so the walk costs
the size of the divergence, not the size of the tree.  This is the
diff3-on-trees fast path, and it is the part smolvfs is well suited to.

**What smolvfs already has that is useful.**

- Immutable, content-addressed trees, so subtree equality is a hash
  compare and unchanged regions are skipped in O(1).
- `tree_diff` (stage 2), which is the per-side change set B to X and B to
  Y expressed another way.
- `cas-layer` itself, to apply the resolved result and build M with
  structural sharing.

**What is missing, and where it stops being storage.**

- **Finding B.**  The algorithm assumes the common ancestor is known.
  smolvfs records a linear snapshot log per ref, not a branching history
  with merge points, so there is no merge-base computation.  Answering
  honestly for arbitrary branching needs a real commit graph, which is a
  version-control data model, not a storage one.
- **Conflict policy.**  The walk can detect a conflict but not decide
  it.  Failing, preferring a side, or recording both are choices an
  application makes, and a usable merge has to represent an unresolved
  conflict somewhere and offer a way to settle it.
- **Merging file contents.**  When both sides edit the same regular
  file, reconciling the two edits is a byte- or line-level merge of
  opaque content.  That is a text or format-specific problem with no
  storage answer; git itself shells out to a merge driver for it.

**The useful seam, if it were ever built,** is narrow: a
`tree_merge3(base, x, y)` that resolves everything decidable at the tree
level and returns the merged root together with the list of conflicting
paths, leaving content merges and conflict policy to the caller, which
then applies its resolutions through `cas-layer`.  That function would
be a reasonable contribution.  The commit graph, the conflict handling,
and the content merge drivers are not; they belong to a version-control
system built on smolvfs, not to smolvfs itself.  None of this is being
built now; the boundary is only noted so it falls in the right place if
it ever is.

## Non-goals

- **Three-way merge and conflict resolution.**  cas-layer applies a
  linear, last-writer-wins order; reconciling divergent edits is a
  separate engine that belongs above storage.  The section above walks
  through what it would take and which pieces smolvfs would contribute.
- **A stored changeset type.**  Deltas stay transient.  If a compact,
  transportable patch object is ever wanted, it is an addition that does
  not change this interface.
- **Reading file contents.**  cas-layer moves hashes.  A producer that
  needs to inspect or transform file bytes does so before the upsert.

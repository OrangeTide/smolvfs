# Changelog

All notable changes to smolvfs are recorded here. The version is defined
in `version.h`; each release is tagged `v<MAJOR>.<MINOR>.<PATCH>`. Dates
are the date the version was bumped.

While the major version is 0 the API may still change between minor
versions. A minor bump adds features and stays backward compatible with
the previous minor where noted; a patch bump is fixes only.

## 0.7.0 - 2026-12-28

### Added

- A zstd codec for the `CAS_CODEC_ZSTD` ('S') tag, in `cas-codec-zstd.c`.
  Build with `ZSTD=1` to register it; it links the system libzstd
  (`-lzstd`, override with `ZSTD_LIBS=`) rather than vendoring a copy.
  The decoder requires the payload to be exactly one frame with no
  trailing bytes, the same whole-input guard the deflate codec carries.
  The encoder runs at level 19, overridable with `-DCAS_ZSTD_LEVEL=n`.
- `cas_tree_resolve` walks a slash-separated path under a root tree to
  the object it names, with the root as "/": it honours "." and "..",
  follows symlinks (chroot-style, so an absolute target or ".." cannot
  escape the tree), and stops before the final symlink under
  `CAS_TREE_RESOLVE_NOFOLLOW`. It fills a `struct cas_tree_loc` with the
  resolved hash, mode, owner, and mtime.
- `cas_tree_readfile` reads the whole regular-file blob at a path under a
  root tree into a malloc'd buffer, resolving the path (and a final
  symlink) with `cas_tree_resolve`.
- `cas-tar`: a streaming ustar/pax/GNU tar reader over a caller-supplied
  read callback, so compression stays the caller's concern. Reports each
  member as a `cas_tar_type` rather than a raw typeflag. See cas-layer.md
  for where it fits.
- `cas-layer`: fold an ordered set of filesystem changes (upsert, delete,
  opaque directory) into a new immutable cas-tree root, sharing unchanged
  subtrees with the base by content hash. The working tree is built
  lazily with copy-on-write: a base directory is read only when a path
  walks through it, and commit rewrites only what changed. Symlink
  following in intermediate components is a flag. This is the
  overlay-merge primitive from cas-layer.md, stage 1.
- `cas-sync`: the sync producer side (cas-layer.md stage 2). `cas_sync_diff`
  reports the change set that turns one tree root into another as a stream
  of upsert and delete operations; `cas_sync_apply` applies that set
  straight into a cas-layer; `cas_sync_missing` reports the objects
  reachable from one root but not another, the set a peer must fetch.
  All lean on content addressing to skip unchanged subtrees by hash, so
  the work scales with the divergence. A `cas_layer_ent.blob` now supplies
  the content for any non-directory type, not only regular files, which is
  what a diff and a hard link feed.
- `cas_sync_pack_missing` writes the objects reachable from one root but
  not another into a standalone pack, the bytes a peer that already holds
  the first root needs to gain the second. It is `cas_sync_missing` paired
  with a new subset-pack writer, so a sender computes the delta and a
  receiver imports it with `cas_pack_import`, a transport-agnostic push or
  pull between two depots. When nothing is missing it writes no pack.
- `cas_pack_create_subset` builds a pack of only the objects a keep
  callback accepts. Unlike `cas_pack_create_filtered`, which draws
  carried-forward objects from the pack it is rewriting, the subset writer
  draws them from the store's own `pack.dat`, so a subset built at a fresh
  path is complete whether the kept objects are loose or already packed.
- `cas-oci`: `cas_oci_apply_layer` turns a tar stream into cas_layer
  operations (cas-layer.md stage 3), the glue between cas-tar and
  cas-layer. Under `CAS_OCI_WHITEOUTS` it decodes the overlay conventions
  (a `.wh.NAME` entry deletes NAME, a `.wh..wh..opq` entry marks a
  directory opaque); without the flag every member is an upsert, a plain
  tarball import. It normalizes paths and refuses one that escapes the
  root with "..", resolves hard links against the layer, and caps a single
  file's size. Permission bits are masked to 0777, dropping setuid, setgid,
  and sticky, which carry no meaning for a content-addressed tree. An
  optional `cas_oci_stats` out-parameter accumulates per-kind counts (files,
  dirs, links, devices, whiteouts, opaque, and the setuid, xattr, and
  non-root members a consumer may want to report). Reading the image's JSON,
  verifying digests and diff_ids, decompressing layers, selecting a platform,
  and talking to a registry stay with the caller, which feeds already
  decompressed bytes.
- `examples/cas-sync-pull.c`: a worked depot-to-depot pull. The receiver
  reads its own ref to learn what it has, the sender packs the difference
  with `cas_sync_pack_missing`, and the receiver imports the pack and
  advances its ref. The pack is the only thing that crosses between the
  two halves, so the same two calls do a real network pull with any
  medium in the middle. Build it with `make cas-sync-pull`; it needs no
  dependency beyond the library.

### Fixed

- `cas_oci_apply_layer` refuses a symlink member whose relative target
  climbs above the image root with "..", so an applied tree never stores a
  link that resolves outside it. An absolute target is kept, since a
  chroot-style resolver (as cas-layer follows one) reads it from the root.
- The `smolvfs` build no longer needs GNU `objcopy`. The step that leaves
  a stripped binary beside a `.debug` file and links it back with a
  debuglink runs only where `objcopy` is present, so a host without
  binutils, such as macOS, builds the binary whole rather than failing.
- CI runs `apt-get update` before installing packages in the `test` and
  `analyze` jobs, so a stale runner index no longer 404s on a superseded
  package. The macOS build targets `macos-latest` (Apple Silicon); the
  Intel `macos-13` entry was dropped, since its runner is no longer
  scheduled.

## 0.6.0 - 2026-12-24

### Added

- `cas_new_ro` opens a CAS read-only, taking a shared depot lock so
  several read-only handles can serve one depot at once while a writer
  waits for them to drain. A read-only open needs no write access and
  does not create a missing depot.
- Special-file support in trees. `cas-tree.h` defines the `S_IFLNK`,
  `S_IFCHR`, `S_IFBLK`, `S_IFIFO`, and `S_IFSOCK` type bits, and
  `castool export` recreates symlinks and fifos and skips device and
  socket entries with a warning. `castool import` still stores plain
  files only.
- The `imageset` object type (`cas-imageset.h`): a text manifest that
  names one root tree per variant, with an optional run-configuration
  blob per variant. Garbage collection and fsck recognize the type and
  walk every hash it names.
- `cas_vrec_refs` reads the root and predecessor addresses of a signed
  version record without checking the signature, for reachability use.

### Changed

- `castool export` no longer writes a symlink's target or a device
  node's bytes out as a regular file. It replaces an existing symlink
  at a destination rather than following it.
- Garbage collection follows a signed topic head (`vrec`) to the root it
  publishes and walks the chain of predecessors, keeping every record
  and published root. A depot with a published topic could not be
  collected at all before: the mark phase aborted on the foreign type.
- fsck verifies an `imageset` object's own bytes against its address, so
  a corrupt but still parseable manifest no longer passes.

### Security

A HARDEN audit of the whole surface (see `HARDEN.md` and `HARDEN-REPORT.md`)
closed every BLOCK, HOLD, WARN and OPP finding. The user-visible changes:

- The `cas-fetch` example requires an `https` base URL and follows only
  `https` redirects; a plain `http` base or redirect is refused. This is
  an incompatible change for anyone who pointed it at an `http` origin.
- The store rejects an address containing uppercase hex, and refuses at
  write time an object too large for the read path to load back, rather
  than storing one that cannot be read.
- `castool export` refuses the entry names `.` and `..` (also refused at
  tree load), refuses a symlink target that is absolute or contains `..`,
  caps its recursion depth, and creates files without following a symlink
  or applying a world-writable mode.
- Garbage collection and fsck cap directory-tree recursion depth, so a
  pathologically deep tree aborts collection or is reported corrupt rather
  than overflowing the stack. The `imageset` walker enforces the same
  per-variant and per-config caps the parser does.
- The release workflow runs its write-scoped step only for a tag on
  `main`, and both CI workflows default to read-only permissions.
- Every persistent depot file descriptor opens close-on-exec. A
  `SECURITY.md` names a private vulnerability-reporting route.

## 0.5.1 - 2026-10-05

- Split garbage collection into `cas-gc.c`.
- Fixed the `flock` build under a strict `-std=c99`, and `castool`
  import mtime, both on macOS.
- Documented the CAS-only subset as a supported configuration.

## 0.5.0 - 2026-09-17

- Added online loose-object reclaim and compacting garbage collection.
- Fixed the Makefile default goal so a bare `make` builds everything.

## 0.4.1 - 2026-09-16

- Added `fsync` of the object directory after a loose-object rename.
- Fixed gcc `-fanalyzer` reports, and ran the analyzer at `-O0` as well.

## 0.4.0 - 2026-07-28

- Added signed version records, chain verification, key storage, and the
  `castool` topic verbs, wiring signed records to refs.

## 0.3.0 - 2026-07-27

- Adopted a validate-on-write trust boundary and hardened directory
  canonicalization.
- Entry names must now be well-formed UTF-8. This is an incompatible
  change: a directory written by an earlier version that holds a name
  which is not valid UTF-8 no longer loads. See `README.md` under
  "Versioning" and `FORMAT.md`.

## 0.2.1 - 2026-07-15

- Defined `_DEFAULT_SOURCE` so musl exposes `realpath`.

## 0.2.0 - 2026-07-15

- Added sparse references and history pruning, a runtime logging API, and
  a global compression-policy API.
- Added exclusive depot locking to serialize concurrent access, path
  traversal validation, and durability and bounds-checking fixes.

## 0.1.0 - 2026-07-07

- First tagged release: the content-addressed store, the tree layer,
  packfiles, `castool`, `version.h` as the single source of truth, and
  the vendoring helper.

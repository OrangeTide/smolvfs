# HARDEN rounds 1 and 2 summary

The smolvfs HARDEN audit, 2026-12-24. Round 1 read the whole surface at commit
`6a6df6b` and remediated every BLOCK, HOLD, WARN and OPP finding. Round 2
reviewed the 0.6.0 imported-feature arc and closed two gaps round 1 had named
but not fixed. This is the narrative companion to the ledger. The ledger
(`HARDEN.md`) is the source of truth, `HARDEN-REPORT.md` is the generated top
sheet, and the per-surface reviewer reports are in `HARDEN/`. Every finding
below carries a falsifier in its ledger row; the runnable ones live in
`HARDEN/harness/`.

## Scope

Seven read-only reviewers each took one attack surface:

- store (`cas.c`): the loose-object store, the depot lock, durability.
- pack (`cas-pack.c`): the pack format, its parser, and reclaim.
- tree and gc (`cas-tree.c`, `cas-gc.c`): the directory tree, fsck, mark and sweep.
- codec (`cas-codec.c`, `cas-codec-miniz.c`): compression framing and decode bounds.
- sign and topic (`cas-sign.c`, `cas-topic.c`): version records, signing, publish.
- tool and imageset (`castool.c`, `cas-imageset.c`): the CLI, export, the imageset walker.
- fetch, privacy and supply (`examples/cas-fetch.c`, scripts, CI): the network client,
  what leaves the machine, the build and release path.

Observation came before judgment: each report records the raw facts with
`file:line` first, then the findings with scenario, falsifier, and fix shape.

## Outcome at a glance

85 findings (84 in round 1, one added in round 2). At the close every BLOCK,
HOLD, WARN and OPP row is resolved; only NOTE-tier rows remain open.

| Severity | Count | Fixed | Accepted | Open |
|----------|------:|------:|---------:|-----:|
| BLOCK    | 14    | 14    | 0        | 0    |
| HOLD     | 9     | 8     | 1        | 0    |
| WARN     | 29    | 26    | 3        | 0    |
| OPP      | 3     | 2     | 1        | 0    |
| NOTE     | 30    | 2     | 2        | 26   |
| **Total**| **85**| **52**| **7**    | **26**|

Findings by surface: store 20, tool 14, tree 13, pack 9, codec 7, sign 7,
fetch 6, supply 5, repo 4.

## BLOCK: contracts the project states today

All 14 were fixed. They fall into six groups.

- **Depot locking (H-001, H-002).** `cas_new` promised one writable handle at a
  time, but POSIX record locks are per-process, so two handles in one process
  did not serialize, and closing any one read-only fd dropped the shared lock
  for the rest. The lock moved to `flock` on a per open-file-description basis,
  held for the store's whole lifetime, so writers serialize across processes and
  in-process handles and readers hold a shared lock until they close.
- **gc and fsck fail-closed (H-003, H-031, H-032).** `cas_fsck` returned
  `CAS_OK` when a bucket was skipped or `cas_foreach` failed; gc mark discarded
  log-read errors and treated an unreadable refs directory as an empty mark set,
  which would sweep live data. Each now fails closed on the error instead of
  reporting clean or collecting on a guess.
- **Store parsing and framing (H-004, H-005).** `format_header` admitted a type
  containing a space that `parse_header` then rejected, and `cas_open_loose_raw`
  trusted a 64-byte file with a valid magic and a garbage header. Both now reject
  at the point of admission.
- **Pack parser overflow (H-022, H-023, H-025).** An untrusted footer object
  count and an index offset near 2^64 wrapped `size_t`, so a size guard passed
  and the reader ran out of bounds. The arithmetic is now bounded against the
  file's real capacity. The empty-pack contract (H-025) was also corrected.
- **Fetch trust window (H-007, H-071).** `cas-fetch` renamed a fetched body to
  its final content address before verifying it, and a tree-entry hash was not
  hex-validated, so a hostile origin could place an unverified or misnamed object
  in the depot. Verification now precedes the rename, and entry hashes are
  validated.
- **Signing hook and export traversal (H-050, H-057).** The documented
  `CAS_SIGN_USER` backend hook dispatched to nothing, and `castool export` built
  a destination path from an attacker-controlled entry name, so a `..` entry
  wrote into the parent of the destination. The hook now dispatches, and export
  refuses unsafe names. H-057 was the first finding fixed in the round, with the
  `export_escape` harness.

## HOLD: findings that needed a reader's judgment

Nine rows. Five were fixed outright once re-read (H-033 `parse_entry` reading
past a short final line; H-035 unbounded fsck recursion overflowing the stack;
H-051 a missing head record treated as no head, which hid a rollback; H-072 no
response size cap in `cas-fetch`; H-073 no connect or transfer timeouts). Four
were contract or design calls put to the owner:

- **H-006**: `cas_put_precompressed` stays an unchecked primitive; `cas.h` is
  reworded to say so and to point callers at the checked admission functions.
- **H-024**: reclaim now verifies an htree's pack copy before dropping the loose
  one, so a flipped byte in the checksum-less pack data region cannot cost the
  only good copy.
- **H-034**: gc keeps its deliberate abort-on-unknown-root fail-safe, now
  documented at the mark site (accepted).
- **H-075**: `cas-fetch` requires an https base and refuses plain http, matching
  `DOWNLOAD.md`.

## WARN: resource and robustness hardening

28 rows, 25 fixed and 3 accepted.

- **Store**: reject uppercase hex in addresses (H-009); refuse at
  write a length the read path would reject (H-011); fsync a new bucket's parent
  directory (H-012); open objects with `O_NONBLOCK` and require a regular file
  (H-013).
- **Pack and codec**: check the trailer magic before parse (H-027);
  validate the codec tag before allocating and at length zero (H-043, H-044);
  bound inflate output and reject trailing padding (H-045); zero the decode
  buffer and require a user decoder to report bytes written (H-047).
- **Tool**: cap export recursion depth, reject absolute and
  `..`-bearing symlink targets, create leaves with
  `O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW` under a umask with no post-write chmod,
  and open with a type check (H-058 through H-063); enforce the parser's variant
  count and length caps in the imageset walker (H-064, H-065).
- **Fetch, supply and repo**: require https and redact userinfo in
  error lines (H-074, H-080); require `SMOLVFS_SHA256` for network downloads in
  the vendoring script (H-076); scope the release token to the release job and
  set read-only default permissions on both workflows (H-077, H-078); add
  `SECURITY.md` with a private report route (H-079).
- **Tree and topic**: `cas_tree_dir_add` rejects `.` and `..` names.
  Because the tree loader populates through that function, this also refuses to
  load such a tree, which closes the export escape at the load layer, with the
  export-time name guard (H-057) kept as defense in depth (H-036). The publish
  read-then-commit is documented as atomic under the exclusive depot lock
  (H-052, accepted).

## OPP: opportunities realized

Three rows. Two were fixed in code and one accepted.

- **H-019**: every persistent depot handle now opens close-on-exec. The depot
  and tree lock fds, object read fds, the pack dir and pack-file fds, and the
  signing key fd carry `O_CLOEXEC`; the `mkstemp` temp fds are set `FD_CLOEXEC`
  after creation. The fix was widened past the ledger's `cas.c` scope to
  `cas-pack.c`, `cas-tree.c` and `cas-sign.c`.
- **H-084**: the release workflow's read-only verify job fetches full history and
  fails unless the tagged commit is reachable from `main`. Because the release
  job needs the verify job, a `v*` tag pushed off main never reaches the
  write-scoped release.
- **H-049**: accepted. The per-object 100 MiB cap and ratio check bound any single
  decode, and every in-library multi-object decode path frees each buffer before
  the next, so peak decode memory is one object. A cumulative budget across
  buffers a caller chooses to retain belongs to the caller.

## Round 2: the imported-feature arc

Round 2 re-read the 0.6.0 arc that imported the features round 1 then hardened
(`cas_new_ro`, special-file export, the `imageset` type, the version-record gc
walk). It closed two gaps round 1 had named but not fixed.

- **H-085 (new, FIXED).** gc's mark phase recursed over directory entries, and
  reached imageset variant roots and vrec-published roots the same way, with no
  depth bound. fsck had gained a cap (H-035) but the gc mark path had not, so a
  reachable tree nested past the stack limit would overflow and crash
  collection. The round 1 tree report had named this exact gap ("mark_tree
  recursion depth was not run past 3000") without turning it into a row. A
  depth argument now threads through `mark_tree`, `mark_vchain` and the imageset
  walk context, capped at `CAS_GC_MARK_MAX_DEPTH` (256, the fsck value);
  exceeding it aborts the mark so gc sweeps nothing, matching the H-034
  fail-safe. New falsifier `test_gc_rejects_overdeep_tree`.
- **H-064 (incomplete fix completed).** The round 1 change bounded the imageset
  walker at `IMAGESET_MAXVARIANT * 2` total rows, but `imageset_parse` caps
  variants and configs separately at `IMAGESET_MAXVARIANT`, so a nine-variant
  manifest still passed the walker while the parser rejected it. The H-064
  falsifier would not in fact have passed against the round 1 fix. The caps are
  now per kind, so the walker and the parser agree exactly.

Round 2 also corrected documentation drift from the arc: a garbled README line
on special-file export (device and socket entries are skipped, not recreated),
the `cas-imageset.h` header that overstated its consumers, and a missing
Security section in the 0.6.0 changelog for the hardening done in the arc.

## Accepted with reasoning

Seven rows are kept on purpose, each with its reason in the ledger row:

- **H-008** (store): dedup by address is intentional; a corrupt object at a known
  address is fsck's job to find, not the put path's to repair on every write.
- **H-026** (pack): an mmap SIGBUS on in-place truncation is inherent; the write
  lock covers well-behaved processes and fsck re-reads sizes.
- **H-034** (tree): abort-on-unknown-root is the intended gc fail-safe.
- **H-048** (codec): the object address covers the plaintext, as the spec states.
- **H-049** (codec): the per-object cap bounds each decode; a cumulative budget
  belongs to the caller.
- **H-052** (sign): the publish race is closed by the depot lock's writer
  exclusivity, so a ref compare-and-swap is redundant.
- **H-082** (repo): a public commit address is the maintainer's own choice, not a
  leak; history has no `/home` path leaks.

## Falsifiers

Five runnable harnesses are kept in `HARDEN/harness/`, each built against the
real source under AddressSanitizer and UndefinedBehaviorSanitizer, each confirmed
to discriminate (it reproduces the finding when the fix is reverted):

- `export_escape.sh` (H-036, H-057): a crafted `..` tree must not write outside
  the export destination; closed at both the load and export layers.
- `export_symlink.sh` (H-059): export must refuse a symlink with an absolute or
  escaping target.
- `pack_overflow.sh` (H-022): a crafted footer count must not wrap the size
  arithmetic into an out-of-bounds read.
- `sign_user.sh` (H-050): the `CAS_SIGN_USER` backend hook must be dispatched.
- `cloexec_lock.sh` (H-019): an exec'd helper must not inherit the depot lock fd.

Build lines and expected output are in `HARDEN/harness/README.md`. H-085's
falsifier is the unit test `test_gc_rejects_overdeep_tree` (it commits a
300-deep tree as a ref and runs `cas_tree_gc`), run by `make test`. The other
findings carry exact falsifiers in their ledger rows; several were reasoned from
the lines rather than run, and the reports say which.

## What remains open

26 NOTE-tier rows. These are observations and reasoned edge cases, not contract
breaks: documentation clarifications, defensive notes, and smaller robustness
items a later round can take on. No BLOCK, HOLD, WARN or OPP row is open.

## Not checked

Named so the gaps are on the record:

- No broad parser fuzzing under the sanitizers.
- No 32-bit build (H-029 reasoned, not run) and no real power-loss durability
  test (H-012 reasoned from the code and an strace).
- miniz internals beyond the mem-to-mem wrapper, and monocypher non-canonical S
  and small-order points, were not audited.
- gc-versus-writer races under the depot lock were reasoned, not raced.
- The `castool` key and topic CLI paths were not exercised.
- The transient `fopen`'d handles (log, root and key reads) are left inheritable
  across exec: they open and close within one function in a single-threaded
  library, and the portable close-on-exec `fopen` mode is not on every target.
- Several rows (H-011 compressed case, H-018, H-033 full input space, H-071) are
  reasoned or partly reasoned rather than reproduced.

## Verification

The remediation was taken green through the full gate: `make test`,
`MONOCYPHER=1 MINIZ=1 make test`, `make sanitize` (ASan and UBSan), and
`make analyze` (`gcc -fanalyzer`). The report generator validates the ledger
(`rc=0`).

## Release status

The 0.6.0 tag is held. The version was bumped to 0.6.0 in the tree, but no tag
was cut, so the audit's conclusions can settle before a release goes out.

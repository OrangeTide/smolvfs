# HARDEN round: tree and gc surface

Surface: tree text parser, htree parser, entry-name validation, fsck and gc
recursion, and the 0.6.0 foreign-type dispatch (imageset, vrec).
Commit: 6a6df6b.
Files: cas-tree.c, cas-tree.h, cas-gc.c (with reads of FORMAT.md and
cas-imageset.c, cas-sign.c for the dispatch they feed).
Nothing in the repo was edited.

Probes are throwaway C files under /tmp/harden-tree/ (probe1.c to probe9.c).
They link the repo sources directly, with no persistent harness. Build line:

    SRC=/home/jon/Vibe/smolvfs
    gcc -g -I$SRC -I$SRC/third_party -o probeN probeN.c \
        $SRC/cas.c $SRC/cas-codec.c $SRC/cas-tree.c $SRC/cas-gc.c \
        $SRC/cas-pack.c $SRC/cas-omap.c $SRC/cas-sign.c $SRC/cas-topic.c \
        $SRC/cas-imageset.c $SRC/cas-codec-miniz.c \
        $SRC/cas-sign-monocypher.c $SRC/third_party/miniz.c \
        $SRC/third_party/monocypher.c -lz

Probes that touch the filesystem were run as uid 1000 (not root), so chmod
is effective.

## Observed

Contract facts, with the places that enforce them.

- Entry names. cas_tree_dir_add rejects length 0 or over 255, "/", "\n",
  and any name that fails valid_utf8 (cas-tree.c:181-206, checks at 185-192).
  valid_utf8 rejects continuation bytes as leads, truncated sequences,
  overlong forms, surrogates, and codepoints past U+10FFFF (cas-tree.c:135-179).
  "." and ".." are not rejected here (only valid_ref_name rejects them,
  cas-tree.c:873).
- Load path. tree_text_load calls cas_tree_dir_add for every line
  (cas-tree.c:796-805). htree_parse_dir calls cas_tree_dir_add for every
  record (cas-tree.c:517-526). So names are validated on load, not only on add.
- Text tree parse. parse_entry checks only that the name length is 1 to 255
  (cas-tree.c:759-760). The name is copied with memcpy, so an embedded NUL
  is kept in the buffer but truncated by strlen in dir_add.
- Canonical check. tree_text_verify re-parses, re-serializes, and compares
  bytes (cas-tree.c:1448-1467). htree_verify checks the own-hash, then the
  pinned re-encoding (cas-tree.c:1489-1530).
- Admission. cas_tree_check_object hashes non-tree, non-htree types and
  checks only the hash (cas-tree.c:1579-1586). An imageset or vrec object is
  admitted on hash alone, with no structural check.
- Text tree parse input. parse_entry calls sscanf on a pointer into the
  object, with no NUL terminator and no length bound (cas-tree.c:738-740).
  The line ends at a '\n' that is inside the object, but sscanf skips
  whitespace, and '\n' is whitespace.
- cas_tree_check_object for "tree" hashes the input first (cas-tree.c:1583-1586),
  then calls tree_text_verify (cas-tree.c:1588-1590). A caller that supplies
  a self-consistent hash reaches parse_entry with attacker-chosen bytes.
- htree record framing. keylen is bounded to 255 before the sum with pos
  (cas-tree.c:499-501). The sums are size_t (cas-tree.c:501, 580, 590).
- htree rec_end. rec_end is taken from cdb_len cast to uint32_t
  (cas-tree.c:479). Table offsets lower the bound (cas-tree.c:481-487).
- Allocation. Entries grow by doubling, and only after a record parses
  (cas-tree.c:194-203). Text and htree records each consume at least about
  65 bytes of object, so the entry count is bounded by object size.
- fsck recursion. fsck_tree recurses once per directory level
  (cas-tree.c:1770). Each frame holds char childpath[4096] (cas-tree.c:1759).
  There is no depth parameter or cap.
- fsck FOREIGN. A non-tree, non-htree ref is reported as FOREIGN and not
  counted as an error (cas-tree.c:1714-1733). The imageset branch goes to
  fsck_imageset (cas-tree.c:1719-1724), which walks the imageset and recurses
  into variant roots through fsck_tree (cas-tree.c:1638-1640).
- gc mark recursion. mark_tree recurses once per directory level
  (cas-gc.c:148-149). The reachable set is checked on entry (cas-gc.c:106-108),
  so repeated visits stop.
- gc mark error propagation. A child whose type is neither tree nor htree and
  is not an imageset or vrec returns CAS_ETYPE (cas-gc.c:121-139). The dir
  loop returns that error up the chain (cas-gc.c:150-153). mark_log_entry
  stores it in mc->rc (cas-gc.c:238-243), and cas_tree_gc returns it without
  sweeping (cas-gc.c:303-307).
- gc mark ignores log errors. mark_ref calls cas_tree_log_read and discards
  its return value (cas-gc.c:248-254). cas_tree_log_read returns CAS_ERR
  partway through a file, after it has already called fn for earlier lines
  (cas-tree.c:1105-1121, 1137-1141, 1145-1146).
- Missing log file. cas_tree_log_read returns CAS_ENOTFOUND when fopen fails
  (cas-tree.c:1098-1101). mark_ref discards that too.
- Missing refs directory. cas_tree_ref_foreach returns CAS_OK when opendir
  fails (cas-tree.c:1398-1401). cas_tree_gc ignores the return value of
  cas_tree_ref_foreach (cas-gc.c:303), so the mark set can be empty while gc
  still runs its sweep (cas-gc.c:318).
- Sweep. sweep_visitor removes every object not in the reachable set and
  older than the cutoff (cas-gc.c:265-287). With grace 0 the cutoff is 0.
- Hash set. hash_set_contains and hash_set_add scan linearly (cas-gc.c:38-64).
  Every mark and sweep check is O(n).
- Trust. FORMAT.md, "Where these rules are enforced": admission checks
  untrusted objects, reads trust the depot, and fsck re-checks periodically.

## Judged

### H-001 HOLD: text-tree parse reads past the object end (sscanf)

- Claim: parse_entry can read one or more bytes past the end of the object
  when the final line has fewer than five fields. The overread is reachable
  from cas_tree_check_object, the admission path, on attacker bytes.
- Lines: cas-tree.c:738-741 (sscanf), 1583-1590 (hash check, then
  tree_text_verify), 790 (parse_entry from tree_text_load).
- Scenario: the object is "%1 1 1 1\n" (9 bytes). The first four conversions
  consume "1 1 1 1". The fifth, %d for mtime_ns, skips the '\n' at offset 8
  and reads offset 9, which is past the object. The result is always
  CAS_ERR, because n then exceeds linelen (cas-tree.c:747), so this is a
  read, not a parse confusion. The same read happens on the depot path in
  tree_text_lookup (cas-tree.c:638) and tree_text_load.
- Falsifier (run): probe2.c places the 9-byte object so that its last byte
  is the last byte before a PROT_NONE guard page, then calls
  cas_tree_check_object("tree", ...) with the hash computed by
  cas_hash_object. Result: SIGSEGV (exit 139). Control probe3.c places the
  same bytes 64 bytes earlier, away from the guard page. Result: rc=-1, no
  fault. The bug is present when the crash appears and absent when it does
  not. ASan (probe1.c, built with -fsanitize=address) did not flag the
  overread, so ASan is not a valid falsifier for this one.
- Fix shape: parse each line from a NUL-terminated copy of the line, or
  replace sscanf with a bounded tokenizer that stops at linelen. Add a check
  that the field count matches before touching the hash.

### H-002 BLOCK: gc mark ignores a failed log read, so live roots are swept

- Claim: cas_tree_gc returns CAS_OK and sweeps the ref's current root when the
  ref's log is corrupt past its first line. The newest entry is the last line
  (commit appends with fopen "a", cas-tree.c:1025), so corruption at
  the tail removes the entry that protects the live root.
- Lines: cas-gc.c:248-254 (return value discarded), cas-tree.c:1105-1121 and
  1137-1141 (partial-read error after earlier fn calls), cas-gc.c:117-118
  (comment says corruption must abort the mark).
- Falsifier (run): probe4.c builds two commits on "main" (T1 with blob A,
  T2 with blob B, newest). Run "./probe4 DEPOT" for the control. Run
  "./probe4 DEPOT2 corrupt" to replace the newest log line with "junk".
  Control: gc rc=0 removed=0, blob B kept, T2 kept. Corrupt: gc rc=0
  removed=2, blob B GONE, T2 GONE, and .root still names T2. The bug is
  present when the corrupt run removes T2 and B. The fixed version must return
  an error and remove nothing.
- Fix shape: mark_ref must propagate cas_tree_log_read errors to mc->rc. Only
  CAS_ENOTFOUND for a log with no .root may be treated as "nothing to mark".
  Alternatively, mark the .root target as well, so the live root does not
  depend on the log alone.

### H-003 BLOCK: unreadable refs directory or ref log makes gc sweep live data

- Claim: gc treats an unreadable refs directory, or an unreadable .log, as an
  empty set of roots and then sweeps everything older than the grace period.
  The failure is silent and gc returns CAS_OK.
- Lines: cas-tree.c:1398-1401 (opendir failure returns CAS_OK),
  cas-gc.c:303-307 (ref_foreach return ignored), cas-tree.c:1098-1101 (fopen
  failure returns ENOTFOUND), cas-gc.c:252 (log read return ignored).
- Falsifier (run): probe9.c "make" creates a depot with one committed tree
  and one blob. Control: "./probe9 DEPOT gc" with no permission change gives
  gc rc=0 removed=0. Test A: chmod 000 DEPOT/refs, then "./probe9 DEPOT gc"
  gives rc=0 removed=2, and the live blob and tree are gone. Test B: chmod 000
  DEPOT/refs/main.log, then gc gives rc=0 removed=2. The bug is present when
  the live objects are removed. The fixed version must return an error when a
  ref exists but cannot be read.
- Fix shape: make cas_tree_ref_foreach return an error when opendir fails with
  anything other than ENOENT. Make cas_tree_gc abort when either the foreach or
  a ref's log read fails. Run gc only when the refs directory is readable.
  EMFILE, EACCES, and EIO all reach the same path, so a transient failure is
  enough to trigger it.

### H-004 HOLD: one mistyped or unparseable object under a ref aborts all of gc

- Claim: a directory entry with a directory mode whose child is a blob, or an
  imageset whose bytes do not parse, makes mark_tree return an error. The
  whole gc then fails without sweeping. An admitted object can cause this
  permanently. fsck reports the same object as FOREIGN and returns success, so
  the two tools disagree.
- Lines: cas-gc.c:121-139 (ETYPE and imageset walk errors returned),
  cas-gc.c:150-153, cas-tree.c:1579-1586 (a non-tree type is admitted on hash
  alone), cas-tree.c:1714-1733 (fsck does not count FOREIGN as an error),
  cas-imageset.c:190-204 (walk returns CAS_ERR on malformed input).
- Falsifier A (run): probe5.c builds a tree whose entry "d" has mode 040755
  and points at a blob. Mode 040755 gives gc rc=-5 (CAS_ETYPE), removed not
  set, and an unrelated orphan blob is kept. fsck reports status 5 (FOREIGN)
  and returns 0. Control, same program with mode 0100644: gc rc=0 removed=1 and
  the orphan is GONE. The bug is present when gc returns an error and the
  orphan survives.
- Falsifier B (run): probe6.c stores the bytes "\x01\xff junk" under type
  imageset with cas_put_object, makes it the ref root, and runs gc. Result:
  rc=-1, orphan kept. Control: empty tree as the root, rc=0, orphan GONE. The
  bug is present when a junk imageset blocks gc. Note that cas_put_object is
  the unchecked primitive. The checked path (cas_tree_put_checked) admits the
  same bytes on hash alone (reasoned, not run, from cas-tree.c:1579-1586).
- Fix shape: treat a child that is not a directory but has a directory mode,
  or an imageset that fails to parse, as a per-object error that is counted
  and reported. Mark it as reachable and let gc continue, or validate imageset
  structure on admission. Make fsck and gc agree on what counts as an error.

### H-005 HOLD: fsck recursion has no depth bound and overflows an 8 MB stack

- Claim: fsck_tree recurses once per directory level with a 4096-byte path
  buffer in every frame. The stored chain is unbounded, and FORMAT.md sets no
  depth limit. An admitted deep chain therefore crashes fsck.
- Lines: cas-tree.c:1759 (childpath[4096] per frame), 1770 (recursion),
  1638-1640 (imageset variant recursion uses the same function).
- Falsifier (run): probe7.c builds a chain of N nested trees (each holds one
  directory entry "d" with mode 040755 pointing at the next). Run
  "./probe7 DEPOT 3000 fsck" with the default 8 MB stack: exit 139 (SIGSEGV).
  Control: "./probe7 DEPOT 500 fsck" exits 0 with the default stack. Second
  control: "ulimit -s unlimited; ./probe7 DEPOT 3000 fsck" exits 0. The bug is
  present when depth 3000 faults with the default stack and passes with an
  unlimited stack. This is stack exhaustion, not a logic error.
- gc: probe7.c with "gc" passed at depth 3000 under the default stack. A run
  at depth 20000 was started and then stopped, because object creation with
  fsync was too slow to finish. The gc result at 20000 is reasoned, not run.
  The mark frame is smaller than the fsck frame, so the crash depth is much
  larger. Still unbounded.
- Fix shape: make the walk iterative with an explicit heap stack, or cap the
  depth (for example at 1024) and report CAS_TREE_FSCK_CORRUPT past the cap.
  Move childpath to the heap or build it per level from a bounded buffer.
  Apply the same change to mark_tree.

### H-006 WARN: "." and ".." are accepted as entry names

- Claim: cas_tree_dir_add and the verify path accept an entry named "..". The
  stated name rules (FORMAT.md, "Entry names") forbid "/", "\n", and NUL, and
  require UTF-8, so ".." is conforming. A consumer that joins names into a path
  could escape its directory. Two consumers already reject it (vfs.c:240 and
  cas.c:412), so the risk is mainly for other consumers and for future code.
- Lines: cas-tree.c:187-192 (no "." or ".." check), cas-tree.c:873 (rejected
  only for ref names), FORMAT.md "Entry names" (rule set omits dot names).
- Falsifier (run): probe8.c calls cas_tree_check_object on a canonical text
  tree with one entry named "..". Result: check=0 (admitted). Control entry
  "ok" also gives check=0. A fix that rejects dot names must give check=-1 for
  "..". The bug is present while "..", the control, and "." stay admitted.
  (Control for "." was not run; it follows from the same code path.)
- Fix shape: reject "." and ".." in cas_tree_dir_add. Amend FORMAT.md to list
  them under the name rules. Because this tightens admission only, existing
  readers stay compatible, but it may reject stored trees. Check that no
  stored object uses these names before changing it.

### H-007 NOTE: gc and fsck set operations are quadratic

- Claim: hash_set_contains is a linear scan, and hash_set_add calls it, so
  each mark and each sweep check costs O(n). Total cost for a store with n
  objects is O(n^2). A large depot will take impractically long to collect.
  This is a denial-of-service concern only for a depot a peer can fill.
- Lines: cas-gc.c:38-45, 47-64, 270 (sweep check), 330 (keep_reachable).
- Falsifier (reasoned, not run): time cas_tree_gc with 5000 and 50000
  unreferenced blobs at grace 0. Expected ratio near 100 if the cost is
  quadratic. A hash table or sorted array with binary search gives a ratio
  near 10. The measured depth-3000 run was dominated by fsync during object
  creation, so it does not isolate this cost.
- Fix shape: use an open-addressed table keyed on the 64-character hash.

### H-008 NOTE: tree_text_lookup returns names that load would reject

- Claim: cas_tree_lookup on a text tree compares names and returns the matching
  entry without checking UTF-8, "/", or NUL. cas_tree_load rejects the same
  object. A caller of lookup can receive a name that the admission path would
  never have stored. The depot is trusted on read, so this only matters after
  depot damage or when an object was written with the unchecked
  cas_put_object_at.
- Lines: cas-tree.c:606-659 (no dir_add or valid_utf8 call), 644-649 (match
  returns e), 730-765 (parse_entry name length only).
- Falsifier (reasoned, not run): store a tree with the name "a/b" through
  cas_put_object_at. cas_tree_lookup(name "a/b") returns CAS_OK. cas_tree_load
  on the same object returns CAS_ERR. A fix that validates the matched name
  makes lookup return CAS_ERR. The bug is present while lookup returns CAS_OK.
- Fix shape: run valid_utf8 and the separator check on the matched name before
  returning it. Cost is per match only, so the O(1) claim for htree is not
  affected.

### H-009 NOTE: htree length truncated to 32 bits

- Claim: htree_parse_dir narrows cdb_len to uint32_t for rec_end. An object of
  4 GiB or more gets a wrong record bound. The canonical re-encode then rejects
  the object, so the effect is a spurious rejection and no forgery.
- Lines: cas-tree.c:479 (uint32 cast), 485-486, 565-566 (lookup uses size_t).
- Falsifier (reasoned, not run): an htree of more than 4 GiB. Expected result is
  CAS_ERR from htree_verify. The bug is present if a well-formed object of that
  size is rejected. Practical impact is low because objects this large are
  not expected for directories.
- Fix shape: keep rec_end as size_t throughout.

### H-010 NOTE: entry count grows in int, overflow at 2^30 entries

- Claim: cas_tree_dir_add computes newcap as dir->_cap * 2 in int
  (cas-tree.c:195). Above 2^30 entries this overflows. Reaching it requires an
  object of roughly 70 GB or more, which cannot be loaded into memory in
  practice.
- Lines: cas-tree.c:53-54 (int count and _cap), 195 (int doubling).
- Falsifier (reasoned, not run): add 2^30 + 1 entries to a dir and observe the
  overflow in newcap. Not worth the memory cost to run.
- Fix shape: compute newcap in size_t and check against INT_MAX before use.

### H-011 NOTE: a non-directory entry that points at a tree is not walked

- Claim: mark_tree and fsck_tree both treat an entry whose mode is not a
  directory as a blob, and neither descends into it. A tree placed under a file
  mode keeps only its own hash marked. Its children are swept. The two tools
  agree, so this is not a mismatch. It does mean a tree can be reachable only
  as a file and lose its descendants.
- Lines: cas-gc.c:154-159, cas-tree.c:1774-1797.
- Falsifier (reasoned, not run): tree T2 has entry "f" with mode 0100644 and
  points at tree T3, which holds blob B. Commit T2 as the root, run gc at grace
  0. Expected: B is removed. Control: change "f" to mode 040755, then B is kept.
  The bug is present if B is removed under the file mode. Whether that is a
  bug depends on whether a file entry may name a tree. FORMAT.md says it may not.
- Fix shape: reject a non-directory entry whose child type is tree or htree
  when the tree is admitted, or leave as is and document it.

## What holds

- Overlong UTF-8, surrogates, codepoints past U+10FFFF, bad lead bytes, and
  truncated sequences are all rejected by cas_tree_dir_add and by
  cas_tree_check_object (probe8: "C0 AF", "ED A0 80", "F4 90 80 80", "FF",
  and "C3" at end of name all return -1).
- A name with an embedded NUL is rejected on admission because the
  re-serialized text differs (probe8, "a\0/b" returns -1).
- "/" and "\n" are rejected at cas_tree_dir_add (cas-tree.c:189).
- The canonical text check re-serializes and compares bytes (cas-tree.c:1463),
  so a non-canonical tree cannot be admitted.
- The htree check compares the own-hash and the pinned re-encoding
  (cas-tree.c:1514-1529). A table that points outside the record region fails
  the pinned comparison.
- The htree record bounds are size_t and the keylen is bounded before it is
  added (cas-tree.c:499-501, 580-591).
- No allocation is sized from an untrusted count. Entries grow only after
  a record parses (cas-tree.c:194-203).
- mark_vchain terminates. Each iteration either returns or adds a hash to a
  finite set (cas-gc.c:183-219).
- mark_tree terminates on a cycle, since the reachable set is checked on entry
  (cas-gc.c:106-108). Hashing makes cycles impossible anyway.
- fsck does not count FOREIGN as an error and does not descend into it
  (cas-tree.c:1714-1733). A config blob is verified as a leaf (cas-tree.c:1644-1660).
- A missing child is a sparse boundary, not an error, in mark (cas-gc.c:119-120).

Gaps: mark_tree recursion depth was not run past 3000 (H-005). The hash-set
cost (H-007) and the 2^30 count (H-010) are reasoned only. The imageset parser
(cas-imageset.c) was read only where gc and fsck call it. Its internal bounds
were not reviewed in full. The vrec path (cas_vrec_refs, cas-sign.c:228-243)
was read only for its length and magic checks. No check was made for races
between gc and a concurrent writer; the depot lock is outside this surface.

## Round 2 (arc review, 2026-12-24)

A review of the imported-feature arc (cas_new_ro, special-file export, the
imageset type, the vrec gc walk) turned the gap the round 1 report named
("mark_tree recursion depth was not run past 3000") into a recorded finding
and closed it.

### H-085 WARN: gc mark recursion has no depth bound, unlike fsck

- Claim: `mark_tree` (cas-gc.c) recurses over `S_IFDIR` entries, and reaches
  imageset variant roots and vrec-published roots the same way, with no depth
  cap. fsck gained `CAS_TREE_FSCK_MAX_DEPTH` (H-035) but the gc mark path did
  not, so a reachable tree nested past the stack limit overflows and crashes
  collection instead of being reported.
- Lines: cas-gc.c:103-172 (the recursion at :157), reached from mark_ref,
  mark_vchain and mark_imageset_ref.
- Scenario: a ref names a tree nested a few thousand directories deep. gc marks
  it, recurses a frame per level at a few kilobytes each, and overflows the
  8 MB stack. fsck already rejects the same tree.
- Falsifier: `test_gc_rejects_overdeep_tree` commits a 300-deep tree as a ref
  and runs `cas_tree_gc`. With the cap it returns `CAS_ERR`; without it the
  mark succeeds (and a deeper tree faults). Confirmed discriminating.
- Fix: a depth argument threaded through `mark_tree`, `mark_vchain` and the
  imageset walk context, capped at `CAS_GC_MARK_MAX_DEPTH` (256, the fsck
  value). Exceeding it aborts the mark, so gc sweeps nothing, matching the
  fail-closed stance of H-034.

### H-064 follow-up: the imageset walker cap was incomplete

The round 1 fix bounded the walker at `IMAGESET_MAXVARIANT * 2` total rows.
That did not match `imageset_parse`, which caps variants and configs
separately at `IMAGESET_MAXVARIANT`, so a nine-variant manifest still passed
the walker while the parser rejected it. The H-064 falsifier ("walk a
nine-variant imageset: a fixed walker rejects") would not in fact have passed
against the round 1 fix. The caps are now per kind, so the walker and the
parser agree exactly.

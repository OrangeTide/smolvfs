# HARDEN: TOOL and IMAGESET surface

Surface: castool export/extract path, castool argument handling, imageset text parser and walker.
Commit: 6a6df6b (main).
Files: castool.c, cas-imageset.c, cas-imageset.h. Read for contracts: FORMAT.md, cas-tree.c, cas-tree.h, cas-gc.c, cas.h.
Method: read-only review. Probes were run only from a throwaway scratch directory under /tmp (the scratchpad), linking the existing object files and the built castool binary. Nothing in the repo was edited.

Nothing in the repo was edited.

## Observed

Export path (castool.c):

- O1. castool.c:603-605. `export_tree_r` builds `path` as `"%s/%s"` with `destdir` and `e->name`, into `char path[4096]`. No check on `e->name` happens in castool.c before the join.
- O2. castool.c:611-614. Guard: `lstat(path)`; if it is a symlink, `unlink(path)`. Runs before every entry type.
- O3. castool.c:617-621. CHR, BLK and SOCK entries print "skipping" to stderr and create nothing. The function does not change its return code.
- O4. castool.c:622. FIFO: `mkfifo(path, e->mode & 0777)`; `EEXIST` is ignored.
- O5. castool.c:629-649. SYMLINK: blob read via `cas_open`, length must be below 4096 and non-zero, target copied verbatim, then `symlink(target, path)`. Target is not checked for absolute paths, `..`, or NUL.
- O6. castool.c:651-663. DIR: `mkdir(path, 0755)`, `EEXIST` ignored, then `export_tree_r(ct, e->hash, path)`. There is no depth limit.
- O7. castool.c:676-690. REG: `fopen(path, "wb")` (follows symlinks, does not check `st_nlink`), write, then `chmod(path, e->mode & 0777)`.
- O8. castool.c:386-416 and 409. `print_tree_r` recurses with `char newprefix[4096]` per level, no depth limit, and names are printed raw.
- O9. castool.c:1030-1032. `pack.dat` path is `char path[512]` built with `snprintf`, truncation not checked.
- O10. castool.c:64, 98, 124-135. `arglist_add` doubles `int cap`. `expand_at_file` reads with `fgets(line[4096])`.
- O11. castool.c has no reference to imageset. imageset callers are cas-gc.c:130 and cas-tree.c:1688 (fsck).

Name validation (cas-tree.c, FORMAT.md):

- O12. cas-tree.c:182-193 (`cas_tree_dir_add`). Name length is 1 to 255 via `strlen`. Rejects `/` and `\n`. Requires well-formed UTF-8. Does not reject `.`, `..`, NUL inside the bytes (strlen stops at NUL), or C0 control bytes other than `\n`.
- O13. Every tree source uses `cas_tree_dir_add`: text parse at cas-tree.c:802, htree parse at cas-tree.c:523, and `parse_entry` at cas-tree.c:756-763 (which also checks `namelen`).
- O14. cas-tree.c:873 rejects `.` and `..` only for ref names (`valid_ref_name`), not for tree entry names.
- O15. FORMAT.md:261-265 states names must not contain `/`, `\n`, or NUL, and must be UTF-8. It says nothing about `.` or `..`.

Imageset (cas-imageset.c, cas-imageset.h):

- O16. cas-imageset.c:31-44 (`copy_span`). With `truncate=1` it cuts to `cap-1` silently. Used for name[64], ver[64], upstream[1024], importer[64] (cas-imageset.c:286-292). Return values are ignored.
- O17. cas-imageset.c:65-66. A line starting with space, tab or CR (except a leading CR) is skipped as a continuation, in both walker and parser.
- O18. cas-imageset.c:112-138 (`parse_ref`). Variant is the first run of non-blank bytes. `is_blank` is space, tab, CR, so NUL is not a separator. Variant length must be below 64 bytes here. Hash must be exactly 64 bytes and pass `cas_valid_hash`.
- O19. cas-imageset.c:156-187 (`walk_field`) has no variant count cap and no variant length cap below 64. Rows are appended to a `realloc`-grown array (cas-imageset.c:170-179).
- O20. cas-imageset.c:206-212 and 216-220. Walker checks duplicates and config-to-variant linkage with nested loops over all rows. No cap on row count, so the check is O(n^2).
- O21. cas-imageset.c:264-269 (parser). Variant must be below 16 bytes (`IMAGESET_VARIANTLEN`), and count must be below `IMAGESET_MAXVARIANT` (8). Duplicates rejected.
- O22. cas-imageset.c:274-284. Config rows need version 2 and must match a variant. Duplicates rejected.
- O23. cas-imageset.c:314-322. Config rows are attached after the scan. Unknown variant returns -1.

Measured (throwaway probes, see Judged for each):

- M1. Walker accepts 9 variant rows (`cas_imageset_walk` returns 0, 9 visits). `imageset_parse` returns -1 for the same text.
- M2. Walker accepts a 20-byte variant name (0, 1 visit). `imageset_parse` returns -1.
- M3. A row " variant x <hash>" (leading space) is ignored: walk returns 0 with 0 visits, parse returns 0 with `nvariant = 0`.
- M4. Variant `a\0b` parses OK and `imageset_root_for(im, "a")` finds it.
- M5. 60000 unique variant rows: walk returns 0 with 60000 visits in 12.70 s. Built `-O0`, without `-O2`.
- M6. `castool export` of a tree with a `..` directory entry (containing a file `pwned`) into `sandbox/dest` returns rc 0 and creates `sandbox/pwned`, which is outside `dest`.
- M7. Symlink entry `l` with target `/etc/hostname` exports with rc 0, and `readlink` gives `/etc/hostname`.
- M8. Regular file entry mode 100777 exports to mode 777 (`stat -c %a`).
- M9. CHR entry `c` exports with rc 0, prints "skipping device", and creates no file.
- M10. A FIFO entry `p` is exported (rc 0). A later tree with regular file `p` into the same destdir with `timeout 5` returns rc 124 (hang).
- M11. A name containing ESC (0x1b) is accepted by `cas_tree_dir_add` and stored (rc 0 from the probe).

## Judged

Each finding carries a falsifier. "Passing" means the falsifier's expected behavior holds, which proves the finding wrong. Status is either "confirmed by run" (probe output in Observed) or "reasoned, not run".

### H-001 BLOCK: dot-dot and dot directory entries escape destdir

- Claim: `export` accepts a directory entry named `..`, joins it to destdir, and recurses. Writes land in the parent of destdir. Nested `..` entries reach further up. Entry `.` recurses into destdir itself.
- Lines: castool.c:605 (join), 651-660 (mkdir EEXIST then recurse). cas-tree.c:182-193 (no dot check), 523 and 802 (both parsers use it). FORMAT.md:261-265 (silent on dot names).
- Scenario: attacker-supplied tree T1 = {dir `..` -> T2}, T2 = {file `pwned`}. `castool export T1 dest` calls `mkdir("dest/..")`, which returns EEXIST because the parent exists. It then recurses into `dest/..` and writes `dest/../pwned`. Nested `..` chains go further up. Status: confirmed by run (M6). Probe used a throwaway depot under scratch.
- Falsifier: export of a tree whose entry is `..` (or `.`) must fail with nonzero rc before any mkdir, and `<destdir>/../pwned` must not exist afterward. Current: rc 0 and the file exists (M6). A fix that rejects `.` and `..` in `cas_tree_dir_add` flips this to rc != 0.
- Fix shape: reject `.` and `..` (and any name with a NUL) in `cas_tree_dir_add`, so all three parsers and `cas_tree_store` refuse them. Add a second check in `export_tree_r` that refuses those names before the join (defense in depth). Document in FORMAT.md. Longer term, export can use `openat` on a dirfd with `O_NOFOLLOW`, which keeps every write under destdir even if the name check is bypassed.

### H-002 WARN: unbounded recursion depth and path truncation in export and print

- Claim: `export_tree_r` and `print_tree_r` recurse without a depth limit. Each level holds a 4096-byte buffer (`path` in export, `newprefix` in print). A chain of nested single-directory trees will overflow the stack. Past about 4096 bytes of path, `snprintf` truncates the path silently.
- Lines: castool.c:603-605 (path), 409 (newprefix), 651-660 (recursion), 386-416 (print).
- Scenario: a chain of several thousand nested directory trees, each only a few hundred bytes. Stack use is about 4 to 8 KB per level, so 8 MB of stack lasts about 1000 to 2000 levels. Reasoned, not run.
- Falsifier: export of a chain 3000 levels deep must return a clean error (depth cap) and not crash. Current: expected SIGSEGV or truncated writes. Fix that adds a depth cap of, say, 256 flips it to a clean error.
- Fix shape: depth cap in both recursive functions, and an `ENAMETOOLONG` check instead of silent `snprintf` truncation. Or switch to `openat`-based walking, which removes the path buffer.

### H-003 WARN: symlink targets are unchecked, so exported links can point anywhere

- Claim: export creates symlinks with absolute or `..` targets. The targets are attacker-chosen and are created with no validation.
- Lines: castool.c:629-649. Target is copied verbatim (645 calls `symlink`).
- Scenario: a tree with link `l` -> `/etc/hostname` exports successfully. A user or a later tool that follows `dest/l` reads host data. Status: confirmed by run (M7).
- Falsifier: export of a tree with link target `/etc/hostname` must fail with nonzero rc (absolute targets refused), or be opt-in. Current: rc 0 and readlink shows the absolute path (M7). Reasoned: export does not write through the link itself, see "What holds".
- Fix shape: refuse absolute targets and targets whose resolved path leaves destdir, or require an explicit flag. At minimum, print a warning for each such link.

### H-004 WARN: lstat, unlink, create sequence is racy (TOCTOU)

- Claim: the symlink guard runs `lstat` (castool.c:611) and then `unlink` (614). `mkdir` (652), `symlink` (645), and `fopen` (676) run later. A process with write access to destdir can swap a symlink in between. `mkdir` then returns EEXIST and recursion follows the link. `fopen` would follow it too.
- Lines: castool.c:611-614, 645, 652-659, 676.
- Scenario: local concurrent writer in destdir. Reasoned, not run.
- Falsifier: a race harness where a second process replaces `dest/a` with a symlink to an outside directory between the guard and the mkdir. Expected (if fixed): no write outside. Current: write outside. Fix that uses `mkdirat`, `openat` with `O_NOFOLLOW` and `O_DIRECTORY`, and creates with `O_EXCL`, passes it.
- Fix shape: dirfd-based creation (`mkdirat`, `openat(..., O_CREAT|O_EXCL|O_NOFOLLOW)`) for each component.

### H-005 WARN: writes go through pre-existing hard links at the destination

- Claim: the guard handles only symlinks. A regular file at `dest/name` that is a hard link to a file outside destdir is opened with `"wb"` and overwritten through the shared inode.
- Lines: castool.c:611-614 (symlink-only guard), 676 (`fopen "wb"`), 690 (`chmod`).
- Scenario: destdir was prepared by someone with `ln /outside/file dest/name`. Export then rewrites `/outside/file`. Reasoned, not run.
- Falsifier: `ln outside_file dest/f`; export a regular file named `f`; expect `outside_file` unchanged. Current: changed. A fix that creates into a temp name and renames, or refuses `st_nlink > 1`, passes.
- Fix shape: refuse existing entries with `st_nlink > 1`, or write to a temp name in destdir and `rename`. Trust-model note: destdir is user-chosen, so this is lower risk than H-001.

### H-006 WARN: tree-controlled permission bits reach exported files

- Claim: `chmod(path, e->mode & 0777)` applies the stored mode directly, so a tree can create world-writable files.
- Lines: castool.c:690.
- Scenario: a tree entry with mode 100777 exports as a world-writable file. Status: confirmed by run (M8).
- Falsifier: export of mode 100777 must yield a mode with no group or other write bit (for example masked to 0755). Current: 777 (M8).
- Fix shape: mask with `0755` for files that are executable and `0644` otherwise, or strip group and other write bits. Document the chosen policy.

### H-007 WARN: export hangs on a FIFO that a previous export created

- Claim: `mkfifo` `EEXIST` is ignored (castool.c:622). A later regular-file entry with the same name then calls `fopen(path, "wb")` on the FIFO, which blocks until a reader opens it.
- Lines: castool.c:622, 676.
- Scenario: export tree A (FIFO `p`), then tree B (regular `p`) into the same destdir. Status: confirmed by run (M10). rc 124 under `timeout 5`.
- Falsifier: the second export must return nonzero rather than hang. Current: rc 124. Fix that checks `lstat` and refuses an existing non-regular file (or opens with `O_NONBLOCK`) flips it.
- Fix shape: `lstat` before create, and refuse when the existing type differs from the entry's type.

### H-008 NOTE: device and socket entries are skipped with exit status 0

- Claim: export prints "skipping" and returns success. The caller cannot tell from rc that entries are missing.
- Lines: castool.c:617-621.
- Falsifier: export of a tree with a CHR entry must return nonzero or report a count of skipped entries. Current: rc 0 with no file (M9).
- Fix shape: count skipped entries and return a distinct status, or add `--strict`.

### H-009 NOTE: control bytes in names are accepted and printed raw

- Claim: names may contain C0 bytes other than `\n` (ESC, CR, BEL). They are stored, and `castool tree`/`ls` and export diagnostics print them raw, so a listing can carry terminal escape sequences.
- Lines: cas-tree.c:189-192 (no control check), castool.c print_tree_r printf (raw names).
- Falsifier: a name containing 0x1b must be rejected by `cas_tree_dir_add`. Current: accepted (M11, rc 0).
- Fix shape: reject bytes below 0x20 and 0x7f in `cas_tree_dir_add`, which FORMAT.md also needs to state. Or escape them when printing.
- Status: storage confirmed by run (M11). The raw-print effect is reasoned, not run.

### H-010 NOTE: embedded NUL in names is accepted and silently truncated

- Claim: name validation uses `strlen`, so bytes after a NUL are not checked and are dropped by every consumer. FORMAT.md:263 says NUL is forbidden. Code does not enforce it.
- Lines: cas-tree.c:185-186 (`strlen`), 756-763 (text parse copies `namelen` bytes including NUL), 523 and 802.
- Scenario: a text tree line whose name contains `a\0../x` is stored as `a`. Export writes `a`. No escape, because `%s` stops at NUL. Reasoned, not run.
- Falsifier: a tree text line with a NUL inside the name must make `tree_text_load` return CAS_ERR. Current: accepted, name becomes `a`. Fix that rejects NUL in `cas_tree_dir_add` flips it.
- Fix shape: check `memchr(name, 0, rawlen)` against the raw length, not `strlen`.

### H-011 NOTE: silent truncation of fixed path buffers

- Claim: `snprintf` truncation is not checked for `path[4096]` (castool.c:605), `newprefix[4096]` (409), and `pack.dat` `path[512]` (1032). The path is retargeted to a shorter name.
- Lines: castool.c:409, 605, 1032.
- Falsifier: export with a destdir of about 4000 bytes and a 200-byte name must return an error. Current: writes a file with a truncated name, or fails with a misleading error. Reasoned, not run.
- Fix shape: check the `snprintf` return value against `sizeof` and fail.

### H-012 WARN: walker accepts imageset rows that the parser rejects

- Claim: `cas_imageset_walk` has no variant-count cap (IMAGESET_MAXVARIANT = 8) and no 16-byte variant length cap. `imageset_parse` enforces both. The header says every consumer visits exactly the hashes an imageset names, so the two disagree on what a valid imageset is. GC (cas-gc.c:130) and fsck (cas-tree.c:1688) use the walker, so they retain and visit hashes that the parser calls invalid.
- Lines: cas-imageset.c:156-187 and 190-236 (walker, no cap), 264-269 (parser caps). cas-imageset.h:31-32 (limits), 81-85 (walker contract).
- Scenario: an imageset with 9 variant rows, or one with a 20-byte variant. Status: confirmed by run (M1, M2): walk returns 0 with 9 and 1 visits, parse returns -1.
- Falsifier: `cas_imageset_walk` must return CAS_ERR for 9 variant rows (or `imageset_parse` must accept them). Current: walk returns 0 and visits 9 (M1). Fix that applies the same caps in the walker flips it.
- Fix shape: apply the same count and length caps in `walk_field`, or share one validator between walk and parse.

### H-013 WARN: walker duplicate and linkage checks are O(n^2) with no row cap

- Claim: the walker checks duplicates and config linkage with nested loops over all rows, and nothing limits the row count. An imageset object of tens of megabytes causes quadratic CPU time.
- Lines: cas-imageset.c:206-212, 216-220.
- Scenario: 60000 unique variant rows take 12.70 s at -O0 (M5). Object size is bounded only by the store. Confirmed by run (M5), built without optimization, so the absolute number is not representative.
- Falsifier: 60000 rows must be rejected before the quadratic loop (for example by a row cap in `walk_field`). Current: 60000 visits in 12.70 s (M5). Fix that caps rows at the parser limit flips it.
- Fix shape: cap rows in `walk_field` at IMAGESET_MAXVARIANT and config rows at the same limit, which also removes the quadratic term.

### H-014 NOTE: indented variant and config rows are silently dropped

- Claim: any line starting with whitespace is treated as a continuation and skipped, even when it is a `variant` or `config` row. A writer that indents a row loses that variant with no error. The walker then visits fewer hashes than the object names.
- Lines: cas-imageset.c:65-66 (continuation skip), 46-48 (comment).
- Falsifier: " variant x <hash>" must be rejected or visited. Current: walk returns 0 with 0 visits and parse gives nvariant 0 (M3).
- Fix shape: reject a leading-space line whose first word is `variant` or `config`, or treat it as a row. Document the continuation rule for the keys that carry rows.
- Status: confirmed by run (M3).

### H-015 NOTE: NUL inside a variant name is accepted and truncated

- Claim: `is_blank` does not include NUL, so `parse_ref` accepts a NUL inside the variant token. `strcpy` then stops at the NUL, and the stored variant is the prefix.
- Lines: cas-imageset.c:112-121 (token scan, memcpy with length), 272 (strcpy into variant).
- Falsifier: a variant token containing NUL must make `imageset_parse` return -1. Current: parse returns 0 and `imageset_root_for(im, "a")` finds the row (M4). Fix that rejects bytes below 0x20 in `parse_ref` flips it.
- Fix shape: reject NUL and control bytes in variant tokens, as the FORMAT rules do for tree names.
- Status: confirmed by run (M4).

### H-016 NOTE: silent truncation of free-form imageset fields

- Claim: `name`, `version`, `upstream` and `importer` are truncated silently, with return values ignored. Truncation can cut a UTF-8 sequence. No security effect found, since these are not used as paths.
- Lines: cas-imageset.c:31-44, 286-292.
- Falsifier: a name of 100 bytes must make `imageset_parse` return an error or set a flag. Current: returns 0 with a 63-byte name. Reasoned, not run.
- Fix shape: return an error on overflow or record a truncation flag.

## What holds

- Single-component names: every path in export is `destdir/<name>` where `<name>` has no `/` (cas-tree.c:189). Kernel path resolution cannot descend into a subdirectory through an entry name. The `..` and `.` cases are covered by H-001, not by this.
- Symlink write-through is not reachable in one export. Recursion into a name needs a directory entry of that name, so the lstat guard (castool.c:611-614) runs on `destdir/<name>` before `mkdir` or `fopen` touch it. A stored symlink at `destdir/a` is removed before any entry named `a` is created. Names are unique and sorted (cas-tree.c:682-687 and 518-520), so one export cannot put a second `a` in the same directory. The only way past this is a dot name (H-001).
- Cross-export: a symlink left by an earlier export is removed by the same guard when a later tree has the same name.
- Special-file types: CHR, BLK and SOCK create nothing. SETUID, SETGID and sticky bits are masked by `& 0777` (castool.c:622, 690).
- Ownership: export does not chown, so uid and gid from the tree are not applied.
- Directory mode: created directories are 0755 and ignore the stored mode.
- Format strings: every name is passed as a `%s` argument. No name is used as a format string in castool.c.
- Symlink size: `cf.len >= sizeof(target)` is checked (castool.c:630-634 region), and `target[cf.len]` is in bounds.
- Imageset caps: variant count 8 and config count 8 are checked in `parse_field` (264-269, 277-278). Variant token length below 16 is checked (264). Hash must be 64 hex characters and pass `cas_valid_hash` (parse_ref, 134-137). Copies into `variant[64]`, `root[65]`, `config[65]` are bounded by these checks.
- Walker realloc: growth is `cap*2` with a 16-entry start (cas-imageset.c:170-179). On failure the old array is kept and freed at `done`. `oom` is reported as CAS_ENOMEM.
- Version gating: config rows need version 2 in both walker (213-215) and parser (275). Version values other than 1 and 2 are rejected at the magic line (86-88).
- Duplicates and linkage: duplicate variants and duplicate configs are rejected in both walker and parser. Config rows with no matching variant are rejected in both (walker 216-223, parser 314-322).
- Walker and parser both reject a missing magic line and an empty input (scan_fields 97-98).
- Hash and copy bounds: `copy_span` with `truncate=0` on the hash (135) rejects a non-64-byte token.

## Gaps

- Not run: H-002 (depth), H-004 (race), H-005 (hard link), H-009 raw-print effect, H-010, H-011, H-016. Each is marked "reasoned, not run" above.
- No probe built a tree with `.` (the same path as `..`), and no probe built a tree with an embedded NUL in a name. Both need a raw object, which castool cannot create. Probes used the library API.
- Import path (castool.c:445-560): `basename_of` on a directory argument such as `dir/..` was not run. Reasoned: a directory is not read as a blob, and the imported entry is always IFREG.
- Overflow of `int cap` in `arglist_add` (castool.c:64) and `int count` in the tree dir (cas-tree.c:194-195) needs about 2^30 entries. Not practical, not tested.
- `@file` lines longer than 4095 bytes are split by `fgets` (castool.c:98-106). The pieces are paths that exceed PATH_MAX on Linux, so the open fails. Not tested.
- Not tested with a sanitizer build (ASan/UBSan). The probes linked the existing `-O0` objects.
- Scratch probes are in the scratchpad directory. No probe was written into the repo.

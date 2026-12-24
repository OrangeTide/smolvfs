# HARDEN: STORE surface

- Surface: STORE (content-addressed depot primitives)
- Commit: 6a6df6b
- Files in scope: `cas.c`, `cas.h`
- Reference contracts: `ATOLL.md` (A4.0 to A4.3), `FORMAT.md`, `cas.h`
- Probes: throwaway C programs under `/tmp/claude-1000/hardening-store/`, built against the repo sources, uid 1000 (not root). Nothing in the repo was edited.

Nothing in the repo was edited.

## Observed

Facts only. Each line is a file:line reference and a plain description.

### Locking

- `cas.c:479-513` `cas_lock_depot`: opens `<basedir>/.lock` with `O_RDONLY` for readers and `O_RDWR|O_CREAT` for writers (`:493`). Sets `F_RDLCK` or `F_WRLCK` over the whole file (`:498-503`), blocks with `F_SETLKW` (`:505`). Failure path closes the fd (`:506-508`).
- `cas.c:518-525` `cas_unlock_depot`: `close(lock_fd)`, which is the only release.
- `cas.c:531-572` `cas_new_mode`: `mkdir(basedir)` only for writers (`:555-556`). Lock taken at `:558`. Pack opened at `:565-569`.
- `cas.c:586-595` `cas_free`: closes the pack, then unlocks.
- `cas.h:158-159` documents `cas_new` as taking "an exclusive depot lock, so only one writable handle exists at a time".
- `cas.h:165-168` documents `cas_new_ro` as a shared lock where "a writer (cas_new) then waits for them to drain". The handle "must not be used for writes".
- No caller of `cas_new_ro` exists in the code or tests. `grep -rln cas_new_ro` matches only `README.md`, `cas.c`, `CHANGELOG.md`, `cas.h`.
- `README.md:115` and `README.md:2180` describe `flock()`. The code uses `fcntl` record locks. `README.md:901` says the lock is exclusive.

### Path and basedir

- `cas.c:51-52` `CAS_PATH_MAX` 512, `CAS_HEADER_MAX` 32.
- `cas.c:7-11` and `cas.c:43-50` say basedir "should stay under 400 bytes" and that longer basedirs fail with `CAS_ERR`.
- `cas.c:401-432` `validate_basedir`: rejects a `..` component (`:412-418`). Calls `realpath(basedir, NULL)` if the path exists (`:423-429`), frees the result, and discards it. The comment at `:403` says "no symlinks leading outside". The function does not call `lstat`, `readlink`, or `S_ISLNK`.
- `cas.c:434-465` `build_path` and `build_dir`: `snprintf` return checked against `bufsz`.
- `cas.c:483-486` lock path length check against 512. `cas.c:565-569` pack path check, which silently leaves `store->pack` NULL on overflow.

### Object write

- `cas.c:669-687` `format_header`: rejects empty type and `strlen(type) > CAS_TYPE_MAX` (`:676-680`). Does not check the type's characters. The comment at `:672-675` says the preconditions "match the expectations of parse_header".
- `cas.c:693-741` `parse_header`: type ends at the first space (`:704`). Type length 1 to 16 (`:711-713`). Length field digits only (`:723-724`). Overflow check and 1 GiB cap (`:727-734`).
- `cas.c:1027-1138` `cas_put_object`: dedup by `access(path)` or pack lookup, returns `CAS_OK` without reading the file (`:1058-1062`). `mkdir(basedir)` and `mkdir(dir)` unchecked (`:1064-1065`). `mkstemp` in the bucket dir (`:1072`). Data written, then trailer, `fsync(fd)` (`:1106`), rename (`:1124`), `fsync_dir(dir)` (`:1134`). No length bound beyond `format_header` and the header size check (`:1034`).
- `cas.c:1140-1226` `cas_put_object_at`: `valid_hash` only (`:1145`). Does not hash the data. Same dedup (`:1163-1165`), same mkdir and mkstemp pattern, rename (`:1216`), `fsync_dir` (`:1223`).
- `cas.c:1228-1319` `cas_put_precompressed`: codec byte range check (`:1233`), uncompressed payload length check (`:1237-1238`). Dedup returns `CAS_OK` (`:1255-1257`). Writes the payload and V2 trailer, no decode or hash check. Rename (`:1309`), `fsync_dir` (`:1316`).
- `cas.c:1321-1375` `cas_put_object_z`: hashes the plaintext (`:1327`), `cas_exists` short-circuit (`:1331`). Compression attempt when `len >= min_size` (`:1342-1344`). Keeps compressed form when `plen + 1 < len - min_savings` (`:1355-1357`), calls `cas_put_precompressed` (`:1358`). Otherwise `cas_put_object_at` (`:1370`).
- `cas.c:155-167` `cas_compression_config` validates `min_savings_pct` in 1 to 99 (`:162-163`).
- `cas.h:243-244` `cas_put_object_z` returns "CAS_ERR on a bad type/length".
- `cas.h:253-267` `cas_put_precompressed`: "the caller supplies the canonical hash, which is not recomputed or verified here" (`:256-257`). "This is the ingest path for pre-compressed downloads" (`:260-261`).
- `cas.h:225-228` `cas_put_object_at`: "The hash is NOT recomputed".

### Object read

- `cas.c:803-926` `cas_open_object`: `valid_hash` (`:809`). Pack lookup first (`:812-818`). Path built (`:822`), `open(path, O_RDONLY)` (`:825`), no `O_NONBLOCK` and no file-type check. `fstat(fd)` (`:832`). Size check `st_size < 64 || st_size > 1<<30` (`:842-845`). `mmap` of `filesz` (`:849`). Trailer at `ptr + filesz - 64` (`:859-861`). Magic V1 or V2 (`:867-874`). `parse_header` (`:879`). Type copy with length check (`:886-892`). Decode through `cas_codec_region_decode` (`:899-901`). Owned buffer or zero-copy mmap view (`:911-922`).
- `cas.c:928-991` `cas_open_loose_raw`: same open, fstat, size check, and mmap (`:940-968`). Checks magic only (`:977-981`). Copies trailer to caller (`:983`). Does not call `parse_header`.
- `cas.h:287-288` `cas_open_loose_raw` returns "CAS_ERR on a bad hash or malformed trailer".
- `cas.c:993-1006` `cas_open`: type must equal `"blob"` (`:1001`), else `CAS_ETYPE`.
- `cas.c:1008-1025` `cas_close`: clears `_release` before calling it (`:1015-1019`).
- `cas-codec.c:174-238` `cas_codec_region_decode`: raw region must equal `plaintext_len` (`:181-187`). Compressed: `plaintext_len <= CAS_CODEC_MAX_PLAINTEXT` and `plaintext_len / payload_len <= CAS_CODEC_MAX_RATIO` (`:216-219`). `cas-codec.h:154-158` sets the limits to 100 MiB and 256.

### Iteration, fsck, remove

- `cas.c:1403-1456` `cas_foreach`: top-level `opendir` ENOENT returns `CAS_OK` (`:1413-1414`), other errors return `CAS_EIO` (`:1415`). Bucket names must be two chars from `0-9a-f` (`:1421-1425`). Bucket `opendir` failure is skipped silently (`:1436-1437`). Entries filtered by `valid_hash` (`:1442`) and bucket prefix (`:1444-1445`). Callback nonzero stops the walk (`:1446-1450`).
- `cas.c:1503-1572` `cas_fsck_object`: `valid_hash` (`:1506`), loose raw open (`:1511`), packed fallback (`:1515-1516`), `parse_header` (`:1528`), `cas_codec_region_decode` (`:1546`), rehash and compare (`:1565-1571`).
- `cas.c:1597-1609` `cas_fsck`: calls `cas_foreach(store, fsck_visitor, &fc)` (`:1607`) and discards its return value. Returns `CAS_ERR` only if `fc.errors` is nonzero (`:1608`).
- `cas.h:354-355` `cas_fsck` "Returns CAS_OK if all objects passed, CAS_ERR if any failed".
- `cas.c:1615-1627` `cas_remove`: `unlink` by path, `ENOENT` mapped to `CAS_ENOTFOUND`.
- `cas.c:1661-1678` `cas_digest_object` returns `void`. Header snprintf into a 32-byte buffer (`:1665-1666`). On overflow returns with `out` unchanged (`:1668-1669`). Type length not checked.
- `cas.h:382-385` declares `cas_digest_object` as `void`.

### Hex helpers

- `cas.c:375-389` `valid_hash`: `strlen` then `0-9a-fA-F` per char. Uppercase accepted.
- `cas.c:1686-1711` `cas_hex_decode`: accepts uppercase.
- `FORMAT.md:64` "Hashes appear in text form as 64 lowercase hexadecimal". `FORMAT.md:81` "The address is the lowercase".

### Examples (rename-then-verify)

- `examples/cas-fetch.c:166` `rename(tmp, path)` to the final address.
- `examples/cas-fetch.c:172` `cas_fsck_object(store, hash)` after the rename.
- `examples/cas-fetch.c:180` `cas_tree_verify` for `REENCODED`.
- `examples/cas-fetch.c:185` `unlink(path)` on failure.
- `ATOLL.md:136-141` A4.0: "Nothing external is stored before it passes, and nothing that failed is stored at all."
- `ATOLL.md:168-175` the fetched-loose-object row: "`cas_tree_verify` after the write, removing the file if it fails".

### Probe results (run, uid 1000)

- P1: `cas_put_object(s, "a b", "x", 1, h)` returns 0. `cas_open_object(s, &cf, h, ...)` returns -1.
- P2: two `cas_new(d)` handles in one process both return non-NULL.
- P3: `cas_put_object_at` with an uppercase hash returns 0. `cas_foreach` does not list it.
- P4: `cas_put` of content, then overwrite the file with `garbage`, then `cas_put` of the same content returns 0. `cas_fsck_object` returns 1 (`CAS_FSCK_CORRUPT`).
- F1: `cas_fsck` on a depot with one corrupt object returns -1. After `chmod 000` on that object's bucket dir, `cas_fsck` returns 0.
- R1: `cas_new_ro` on a missing depot returns NULL and creates nothing.
- R2: `cas_new_ro` A and B in one process. `cas_free(A)`. Then a second process running `cas_new(d)` acquired the lock while B was still open. `timeout 2` did not expire.
- L1: 64-byte file with V1 magic and a garbage header. `cas_open_loose_raw` returns 0.
- X1: FIFO at the object path. `cas_open` blocks past the 3 s timeout (exit 124).
- B1: basedir of 468 bytes. `cas_new` returns non-NULL, `cas_put` returns -1.
- Q1: `cas_precompressed` ingest of `"AAAA"` under the hash of `"zzzz"` returns 0. `cas_fsck_object` returns 1.
- RW1: `cas_new_ro` handle, `cas_put(s, "x", 1, h)` returns 0.
- D1: `cas_digest_object` with a 40-char type and `out` prefilled 0xAA leaves `out[0]` at 0xAA.
- S1: `strace` of a `cas_put_precompressed` run shows `mkdir("depot/50")`, then `fsync` on the temp file, `rename`, and `fsync` on the bucket dir. No `fsync` on `depot` (the parent that received the new bucket entry).

## Judged

Severity key: BLOCK breaks a stated contract. HOLD needs a human decision. WARN is a real weakness. NOTE is minor. OPP is a protective opportunity.

### H-001 (BLOCK) Writer exclusivity does not hold within one process

- Claim: `cas_new` promises that only one writable handle exists at a time. POSIX record locks belong to the process, so a second `cas_new` in the same process converts or re-acquires the lock without waiting.
- Lines: `cas.c:479-513` (`:505` F_SETLKW, `:499` F_WRLCK), `cas.c:555-558`. `cas.h:158-159`.
- Scenario: any program or library in one process opens two writable handles to the same depot. The second succeeds at once, and two writers run the GC and pack code concurrently. Preconditions: same process, same basedir. Observed with P2.
- Falsifier: run P2 (`probe2`, mode "two writable handles", or the equivalent two `cas_new(d)` calls in one process). Discriminating: the current code prints non-NULL. A fixed code prints NULL for the second handle. A pass with NULL falsifies this finding.
- Fix shape: lock per open file description (`F_OFD_SETLKW`, Linux 3.15 or later, guarded by `_GNU_SOURCE`) or `flock(2)`, which a second open in the same process conflicts with. Alternatively keep a process-wide registry of held depot paths guarded by a mutex. The README already says `flock`, so the fix may align the code with the README. Choice of mechanism is a HOLD for the owner.

### H-002 (BLOCK) Closing one lock fd releases the process's lock for every handle on that file

- Claim: POSIX record locks are dropped when any fd for the file is closed by the process. `cas_free` on one read-only handle therefore drops the shared lock still held by a second read-only handle in the same process. A writer in another process then acquires the lock while readers are still active, against `cas.h:165-168` ("a writer ... waits for them to drain").
- Lines: `cas.c:518-525` (`close` releases), `cas.c:586-595` (`cas_free`), `cas.c:493` (a new fd per handle), `cas.h:165-168`.
- Scenario: a server process hosts several sessions, each with a `cas_new_ro` handle on the same depot. One session ends and frees its handle. A `cas_new` in another process then proceeds while the other sessions are still reading mmapped objects. Observed with R2.
- Falsifier: run R2. Start `probe2 inproc-ro DEPOT` (opens A and B, frees A, sleeps). Within that window run `timeout 2 probe2 writer DEPOT`. Discriminating: the current code prints "writer cas_new: acquired" and exits 0. The fixed code blocks, so `timeout` returns 124 and the writer never prints. Exit 124 falsifies this finding.
- Fix shape: the same as H-001. Per-open-file-description locks (`F_OFD_*`) make each fd's lock independent. Under that scheme, closing one fd leaves the others intact.

### H-003 (BLOCK) `cas_fsck` reports success when part of the depot was never scanned

- Claim: `cas_fsck` returns `CAS_OK` when `cas_foreach` skipped buckets (bucket `opendir` failure) or failed at the top level. `cas.h:354-355` promises `CAS_OK` only if all objects passed.
- Lines: `cas.c:1436-1437` (silent `continue` on bucket open failure), `cas.c:1607` (return value of `cas_foreach` discarded), `cas.c:1608`, `cas.c:1413-1415` (errors return `CAS_EIO` that fsck ignores).
- Scenario: a bucket directory is unreadable (permissions, I/O error, or a directory moved aside). Its objects, including corrupt ones, are never passed to the visitor. `cas fsck` reports a clean depot. Observed with F1 (run as uid 1000).
- Falsifier: run F1. Corrupt one object, run `cas_fsck` (expect -1), `chmod 000` its bucket, run `cas_fsck` again. Discriminating: the current code returns 0 on the second run. A fixed `cas_fsck` returns nonzero (or the bucket is reported). A return of 0 falsifies this finding.
- Fix shape: `cas_fsck` checks the `cas_foreach` return value and treats a skipped bucket or top-level error as failure. `cas_foreach` should count or report skipped buckets, not `continue` silently. A repeated fsck over a partially readable depot should not be able to return `CAS_OK`.

### H-004 (BLOCK) Write-side type check accepts types the read side rejects

- Claim: `format_header` admits any type of 1 to 16 bytes, including spaces. `parse_header` ends the type at the first space and requires digits for the length. The object is stored with `CAS_OK` and can never be read. The comment at `cas.c:672-675` says the preconditions "match the expectations of parse_header", which is false for spaces. `cas.h:243-244` says a bad type returns `CAS_ERR`.
- Lines: `cas.c:669-687` (`:676-680` checks only emptiness and length), `cas.c:693-741` (`:704` first space, `:723-724` digits only), `cas.h:243-244`.
- Scenario: a caller stores an object with a type such as `"a b"` or `"x y"` (for example, a type taken from user input or a future object kind). The write reports success, the depot holds an unreadable object, and a later `cas_open_object` fails. Observed with P1. The same applies to any character that `parse_header` rejects (any type containing a space, for the length field that follows).
- Falsifier: run P1. `cas_put_object(s, "a b", "x", 1, h)`. Discriminating: current code returns 0 and `cas_open_object` returns -1. A fixed write returns `CAS_ERR`. Return of `CAS_ERR` (or a successful read) falsifies this finding.
- Fix shape: `format_header` validates the type charset to match `parse_header` (for example, `[A-Za-z0-9_-]` or printable non-space, with `parse_header` unchanged). Add a round-trip assertion in `cas_put_object` after formatting: `parse_header` on the header bytes must succeed.

### H-005 (BLOCK) `cas_open_loose_raw` returns `CAS_OK` for a malformed header

- Claim: `cas_open_loose_raw` promises `CAS_ERR` on "a malformed trailer". It checks only the magic and never parses the header. A trailer with a valid magic and a garbage header is accepted and copied to the caller.
- Lines: `cas.c:970-983` (magic check, `memcpy` of trailer, no `parse_header`), `cas.h:287-288`. Contrast `cas.c:1528-1532` (`cas_fsck_object` does call `parse_header`).
- Scenario: a damaged or hostile loose object, or a file under the depot with a valid magic. The pack roll-up (`cas-pack.c:841`) copies the trailer and region without validating the header. Observed with L1.
- Falsifier: run L1. Write a 64-byte file with the V1 magic (`CB 4F 42 4A AA 01 00 00`) and bytes `x` for the rest, at the object path for `cas_hash("q", 1)`, and call `cas_open_loose_raw`. Discriminating: current code returns 0. A fixed version returns `CAS_ERR`. Return of `CAS_ERR` falsifies this finding. Note: the `cas-pack.c` downstream effect is reasoned, not run.
- Fix shape: call `parse_header(tr->header, CAS_PACK_HEADER_LEN, ...)` before returning `CAS_OK` and return `CAS_ERR` on failure, as `cas_open_object` and `cas_fsck_object` already do.

### H-006 (HOLD) `cas_put_precompressed` stores unverified bytes and is documented as the download ingest path

- Claim: `cas.h:260-261` calls `cas_put_precompressed` "the ingest path for pre-compressed downloads". `ATOLL.md:136-141` says nothing external is stored before it passes, and `ATOLL.md:156-160` names three admission points. This function is none of the three, and it writes whatever payload and hash it is given. `cas.h:256-257` says "not recomputed or verified here", so the header comment and the trust model disagree. A human must decide whether this is a primitive (then callers must verify and the doc must say so) or an admission point (then it must verify).
- Lines: `cas.c:1229-1319` (no decode, no hash), `cas.h:253-267`, `ATOLL.md:136-160`, `ATOLL.md:168-175`.
- Scenario: a fetch client calls `cas_put_precompressed` with the payload from a server and the hash from the same server. Bytes that do not match the hash are stored at that address. Observed with Q1: the function returns 0 and `cas_fsck_object` returns `CAS_FSCK_CORRUPT`.
- Falsifier: run Q1. `cas_put_precompressed(s, "blob", CAS_CODEC_NONE, "AAAA", 4, 4, H)` where `H` is the hash of `"zzzz"`, then `cas_fsck_object(s, H)`. Discriminating: current code returns 0 and then 1 (`CAS_FSCK_CORRUPT`). An admission-checking version returns `CAS_ERR` and stores nothing, so `cas_exists` returns 0. Either outcome that stores the mismatched bytes passes the falsifier only if fsck is `CAS_FSCK_OK`.
- Fix shape: if it is an admission point, decode the payload (`cas_codec_region_decode` with the plaintext length), hash it with `cas_digest_object`, and compare to `hash` before the rename. If it is a primitive, say so in `cas.h` and make the download caller use `cas_tree_put_checked`.

### H-007 (BLOCK) Fetched objects are renamed to their final address before they are verified

- Claim: `examples/cas-fetch.c` renames the temp file to the final content address (`:166`), then verifies it (`:172`, `:180`), then unlinks it on failure (`:185`). `ATOLL.md:139-140` says nothing that failed is stored at all. Between `:166` and `:185` the unverified bytes sit at the final address. A crash in that window leaves them there. A later `cas_put_object` then returns `CAS_OK` for the address (`cas.c:1058-1062`), so the corrupt object is never replaced and fsck remains the only detector.
- Lines: `examples/cas-fetch.c:166`, `:172`, `:180`, `:185`. `cas.c:1058-1062` (dedup by existence).
- Scenario: a malicious or faulty origin serves bytes that do not match the hash. `cas-fetch` renames them into place. The process is killed (power loss, OOM kill, SIGKILL) before `unlink` at `:185`. The depot now holds the bad object under the good name. Preconditions: a crash in the window. Reasoned, not run.
- Falsifier: a checkable one. `grep -n "rename(tmp, path)\|cas_fsck_object(store, hash)\|unlink(path)" examples/cas-fetch.c` shows rename before verify (`:166` then `:172`), so the current code fails the falsifier "verifies before rename". Runnable: serve bad bytes, use `gdb` or an `LD_PRELOAD` wrapper to send SIGKILL when `unlink` is called on the final path, then check `cas_fsck_object` on that address. Discriminating: current code leaves a file at the final path and `cas_fsck_object` returns `CAS_FSCK_CORRUPT`. A fixed version verifies the temp file before rename and leaves nothing at the final path. The check passes (no file, or fsck OK) only in the fixed version, so a pass here shows the finding is wrong for the current build.
- Fix shape: verify the temp file before rename. Use `cas_tree_verify` on the temp bytes (or an object-layer check on the temp path) and rename only on success. Do not rely on unlink after a rename.

### H-008 (WARN) Dedup returns success for an existing object without checking it

- Claim: `cas_put_object`, `cas_put_object_at`, `cas_put_precompressed`, and `cas_put_object_z` return `CAS_OK` when a file exists at the address (`access(path)`) without reading it. A corrupt object at that address stays corrupt, and the caller that just supplied the correct content is told the write succeeded.
- Lines: `cas.c:1058-1062`, `:1163-1165`, `:1255-1257`, `:1331-1334`.
- Scenario: bit rot or an earlier crash leaves a corrupt file at a content address. A user re-ingests the same content. The put succeeds, and every later read fails until someone runs fsck and repairs by hand. Observed with P4: `cas_fsck_object` returns `CAS_FSCK_CORRUPT` after the second `cas_put` returned 0.
- Falsifier: run P4. Put `"hello world, padding"`, overwrite the object file with `garbage`, put the same content again, then `cas_fsck_object`. Discriminating: current code returns 0 then 1. A repairing put (rehash the existing file, or rewrite via rename on mismatch) returns 0 and `cas_fsck_object` returns 0 (`CAS_FSCK_OK`). A return of fsck `CAS_FSCK_OK` falsifies this finding.
- Fix shape: on a dedup hit, re-read the loose object and rehash it (cheap for `cas_put_object`, where the data is already in hand). On mismatch, replace the file by rename. Keep the fast path for the pack, where the pack's own checks apply.

### H-009 (WARN) Uppercase hashes are accepted and stored at a non-canonical address

- Claim: `valid_hash` accepts `A-F` (`cas.c:383-385`). Addresses are lowercase (`FORMAT.md:64,81`). `cas_put_object_at` with an uppercase hash writes under `<basedir>/<XX>/<HASH>` with uppercase letters, which `cas_foreach` never lists (bucket names must be lowercase `0-9a-f`, `:1421-1425`, and the entry prefix must match, `:1444-1445`). `cas_fsck` therefore does not see the object, and the same content under the lowercase name is stored separately.
- Lines: `cas.c:375-389`, `:1145`, `:1421-1425`, `:1444-1445`, `FORMAT.md:64,81`.
- Scenario: a caller or peer sends an uppercase hash. The object is stored where fsck, GC, and listing cannot reach it. Observed with P3: `cas_put_object_at` returns 0 and `cas_foreach` does not list the hash.
- Falsifier: run P3. `cas_put_object_at(s, "blob", "zz", 2, H_UPPER)` then `cas_foreach` listing. Discriminating: current code returns 0 and an empty list for that hash. A fix that rejects uppercase returns `CAS_ERR`, or one that normalizes lists the object under the lowercase name. Either result falsifies this finding. Callers that depend on uppercase input are unknown (not checked).
- Fix shape: `valid_hash` accepts only lowercase for store addresses, or the write path lowercases before building the path. Document in `cas.h` which case is accepted.

### H-010 (WARN) A read-only handle can write

- Claim: `cas.h:166-167` says a `cas_new_ro` handle "must not be used for writes". Nothing enforces it. `cas_put_object`, `cas_put_object_at`, `cas_put_precompressed`, and `cas_remove` run on a read-only handle. Those writes also run under a shared lock, so two read-only handles can write or delete at once.
- Lines: `cas.c:1027-1138`, `:1140-1226`, `:1228-1319`, `:1615-1627`, `cas.c:531-595` (no flag stored on `struct cas`), `cas.h:165-168`.
- Scenario: a read-only server session calls a write primitive by mistake, or a plugin does. The write succeeds and bypasses the writer lock. Observed with RW1: `cas_put` returns 0 on a read-only handle.
- Falsifier: run RW1. Create a depot with one writable handle, open `cas_new_ro` on it, and call `cas_put(s, "x", 1, h)`. Discriminating: current code returns 0. A fixed version returns `CAS_ERR` and stores nothing. A return of 0 falsifies this finding.
- Fix shape: add a `readonly` field to `struct cas`, set it in `cas_new_mode`, and return `CAS_ERR` from every write and remove entry point.

### H-011 (WARN) Validation of object size is missing on write and enforced only on read

- Claim: `cas.h:243-244` says `cas_put_object_z` returns `CAS_ERR` on a "bad type/length". The write path accepts any `len` (`cas.c:1027-1138`, `:1321-1375`). Reads reject raw objects larger than 1 GiB (file size check `cas.c:842`, header cap `cas.c:733`) and compressed objects with plaintext above `CAS_CODEC_MAX_PLAINTEXT` (100 MiB, `cas-codec.c:216-219`). Objects that are written successfully cannot be read back.
- Lines: `cas.c:733`, `:842`, `cas-codec.c:216-219`, `cas-codec.h:154-155`, `cas.c:1027-1138`, `:1321-1375`, `cas.h:243-244`.
- Scenario: a caller stores a 1 GiB + 1 blob, or a compressible 101 MiB blob through `cas_put_object_z`. Compressed output is small and passes the savings check, so the write succeeds. The read then fails with `CAS_ERR`. Reasoned, not run (it needs a 1 GiB buffer, and the compressed case needs the miniz codec built with `MINIZ=1`).
- Falsifier: `cas_put_object(s, "blob", buf, (1UL<<30)+1, h)` with `buf` an anonymous `mmap` of that size (`MAP_NORESERVE`), then `cas_open_object(s, &cf, h, NULL, 0)`. Discriminating: current code returns `CAS_OK` then `CAS_ERR`. A fixed write returns `CAS_ERR` before writing. A write returning `CAS_ERR`, or a successful read, falsifies this finding. Compressed case: `cas_put_object_z(s, "blob", CAS_CODEC_DEFLATE, zeros, 101<<20, h)` then `cas_open` (reasoned).
- Fix shape: reject `len` above the read-side limit in `format_header` or the write entry points, using the same constants as the read path (one shared constant for raw and for compressed plaintext).

### H-012 (WARN) Durability gaps: the parent of a new bucket directory is not synced, and a dedup hit returns without any sync

- Claim: a new bucket directory is created with `mkdir(dir)` (`cas.c:1065`, `:1168`, `:1260`). Its entry lives in `basedir`, which is never fsynced. `fsync_dir(dir)` syncs only the bucket directory. After a power loss the bucket can vanish along with the object, while the write reported `CAS_OK`. Separately, the dedup path returns `CAS_OK` without fsync (`cas.c:1058-1062`), so a caller that treats `CAS_OK` as durable may depend on an earlier write that never synced its rename.
- Lines: `cas.c:1064-1065`, `:1134`, `:1167-1168`, `:1223`, `:1259-1260`, `:1316`, `cas.c:648-666` (`fsync_dir` helper and its comment, which claims the rename is made durable).
- Scenario: first write to a new bucket, then power loss before the kernel flushes the `basedir` entry. Preconditions: ext4-style metadata ordering or equivalent. Observed partly: S1 shows `mkdir("depot/50")` then `fsync` on the bucket directory only, with no `fsync` on `depot`.
- Falsifier: strace (run as in S1) over `cas_put_precompressed` into an empty new depot. Discriminating: the current trace has no `open` plus `fsync` on the basedir fd after `mkdir("<basedir>/XX")`. A fixed write has an fsync on a basedir fd before returning. A basedir fsync in the trace falsifies the claim. The dedup half is checked by calling `cas_put` twice on the same content with a strace: the second call has no fsync, so a pass needs the second call to fsync or to not depend on the first.
- Fix shape: after creating a new bucket, `fsync_dir(basedir)`. On a dedup hit whose file the process did not create, fsync the bucket directory too (cheap when nothing changed).

### H-013 (WARN) A non-regular file at an object path makes reads hang

- Claim: `cas_open_object` calls `open(path, O_RDONLY)` without `O_NONBLOCK` and without checking the file type. A FIFO at the object path blocks the reader until a writer opens the other end. `cas_open_loose_raw` has the same issue. `cas_fsck` would hang on the same entry.
- Lines: `cas.c:825`, `:940`, `:830-832` (fstat happens after open, so the type is unknown when open blocks).
- Scenario: someone with write access to the depot creates a FIFO named like an object. Any read of that hash, or an fsck of the depot, blocks forever. Observed with X1: `cas_open` did not return within 3 s (exit 124). Precondition: depot write access (the depot is trusted, see `ATOLL.md` trust model), so this is a denial of service against a reader sharing the depot.
- Falsifier: run X1 (`mkfifo` at the object path, `timeout 3 probe3 fifo DEPOT`). Discriminating: current code exits 124. A fixed version (`O_NONBLOCK` on open with `fstat` and `S_ISREG` check, or `open` after a `stat` check) returns `CAS_ERR` within the timeout and prints the rc. A return inside the timeout falsifies this finding.
- Fix shape: `open(path, O_RDONLY | O_NONBLOCK)`, then `fstat`, then reject `!S_ISREG(sb.st_mode)` before `mmap`.

### H-014 (NOTE) `validate_basedir` comment claims a symlink check that the code does not perform

- Claim: the comment at `cas.c:403` says the validator checks for "no symlinks leading outside". The code runs `realpath` to test that the path resolves, frees the result (`:423-429`), and returns 0. It never compares the resolved path with the given one, never calls `lstat`, and never checks any component for a symlink. The comment overstates the check.
- Lines: `cas.c:401-432`, `:403`, `:420-429`.
- Scenario: a basedir that goes through a symlink is accepted. Whether that is wrong depends on what "outside" means, which the code never defines, so this stays a documentation gap.
- Falsifier: `grep -n "readlink\|lstat\|S_ISLNK" cas.c` returns no match in `validate_basedir`. A match inside `validate_basedir` falsifies the finding (the check would then exist). Behaviour check: `ln -s /tmp/x /tmp/y/l` then `cas_new("/tmp/y/l")` returns non-NULL, which is consistent with the finding.
- Fix shape: either make the comment match the code ("resolves, does not reject symlinks") or define an allowed root and check the resolved path against it. The `realpath` result is discarded, so the check cannot be a TOCTOU guard as written.

### H-015 (NOTE) `CAS_PATH_MAX` limits are inconsistent with the documented basedir limit

- Claim: the comment says basedir "should stay under 400 bytes" and that longer paths fail. The lock path check (`cas.c:483-486`) admits basedirs up to about 504 bytes. `build_path` (`:434-449`) then fails for any object path above 511 bytes, which is basedir plus 68. A depot with a basedir of about 445 to 504 bytes opens successfully, lists its objects, and fails every put, get, and remove.
- Lines: `cas.c:7-11`, `:43-50`, `:483-486`, `:434-449`.
- Scenario: a long but legal path. `cas_new` returns a handle, `cas_put` returns `CAS_ERR`. `cas_fsck` reports every listed object as corrupt (`CAS_FSCK_CORRUPT` from `cas_open_loose_raw`'s `CAS_ERR`), so the failure is loud but misleading. Observed with B1 at 468 bytes: `cas_new` non-NULL, `cas_put` returns -1.
- Falsifier: run B1 with a basedir of 445 bytes or more (the probe used 468). Discriminating: current code prints non-NULL and `cas_put` rc -1. A fixed code (limit basedir to the object-path budget) prints NULL from `cas_new`. A NULL from `cas_new` falsifies the finding.
- Fix shape: check `strlen(basedir) + CAS_HASH_HEX + 16 < CAS_PATH_MAX` in `cas_new_mode` and return NULL. Update the comment to the real limit.

### H-016 (NOTE) `cas_digest_object` fails silently and has no error return

- Claim: `cas_digest_object` returns `void`. When the type is long enough that `"type len"` does not fit in the 32-byte header, it returns with `out` untouched. The caller gets no error, and `cas_hash_object` returns `CAS_ERR` for the same input.
- Lines: `cas.c:1661-1678` (`:1665-1669`), `cas.h:382-385`, contrast `cas.c:669-687` (`format_header` rejects types above 16 bytes).
- Scenario: a caller computes a digest for a type above about 29 bytes, uses the digest without checking, and compares it to a stored address. The comparison fails or, if `out` was zeroed, compares equal to zero. Callers in this file zero `out` first (`cas.c:1493`, `:1562`), so the internal uses are safe. External callers are not checked.
- Falsifier: run D1. `cas_digest_object("abcdefghijklmnopqrstuvwxyzabcdefghijkl", "x", 1, out)` with `out` prefilled 0xAA, then check `out[0]`. Discriminating: current code leaves 0xAA. A fixed version (error return or a digest of the full header) changes `out` or reports. Leaving `out` at 0xAA with no error falsifies nothing, which is the finding. The stronger falsifier: a fixed version that rejects the type returns non-void and the call site in the fixed build must check it.
- Fix shape: return `int` and reject types that do not fit, matching `cas_hash_object`. Or reject types above `CAS_TYPE_MAX` as `format_header` does.

### H-017 (NOTE) The shared-lock API has no test coverage

- Claim: no test or caller exercises `cas_new_ro`. The new locking behaviour (H-001, H-002, H-010) is therefore untested.
- Lines: `cas.c:479-584`. `grep -rn cas_new_ro` matches `README.md`, `cas.c`, `CHANGELOG.md`, `cas.h` only. No `test_*.c` match.
- Scenario: a regression in `cas_lock_depot` for the read-only case ships without a failing test.
- Falsifier: `grep -rln cas_new_ro --include=test_*.c .` returns no match. A match in a test file falsifies the finding.
- Fix shape: add a test covering two read-only handles in one process, a writer in a second process blocked until both are freed, and a read-only open on a missing depot returning NULL with no directory created.

### H-018 (NOTE) mmap-backed reads fault if the file is truncated while mapped

- Claim: `cas_open_object` maps the file with the size from `fstat` (`cas.c:830-849`) and returns a zero-copy view into it (`:919-921`). A process that truncates the file after the map and before the read gets `SIGBUS` on access. The depot lock blocks cooperating writers only.
- Lines: `cas.c:830-849`, `:919-921`.
- Scenario: a process outside the locking protocol (an operator script, another tool) truncates an object file while a reader holds a zero-copy view. The reader crashes. Reasoned, not run.
- Falsifier: open a zero-copy object with `cas_open_object`, then `truncate(path, 0)` from a second process, then read `cf.data[0]`. Discriminating: current code faults (signal 7). A fixed version that copies or checks against a re-stat does not fault. A non-faulting read falsifies this finding for that setup.
- Fix shape: none is required for cooperating writers. Note the limit in `cas.h`. Copying the object for files below a threshold removes the fault class if it matters.

### H-019 (OPP) Lock and temp fds lack `O_CLOEXEC`

- Claim: the lock fd (`cas.c:493`), temp files from `mkstemp` (`:1072`, `:1175`, `:1267`), and object read fds (`:825`, `:940`) are not close-on-exec. A hosting process that `exec`s helpers passes these fds to them. The helper keeps an open handle on the depot lock file, which is harmless for POSIX record locks but leaks.
- Lines: `cas.c:493`, `:825`, `:940`, `:1072`, `:1175`, `:1267`.
- Scenario: a process-per-session host runs `exec` for a helper. The helper inherits the `.lock` fd. Its lifetime is tied to the helper, not the lock.
- Falsifier: `ls -l /proc/<pid>/fd` from a helper spawned while a handle is open lists the `.lock` fd. Discriminating: with `O_CLOEXEC` the fd is absent. A listing that omits `.lock` falsifies the finding.
- Fix shape: add `O_CLOEXEC` to every `open` and use `mkostemp(tmp, O_CLOEXEC)`.

### H-020 (NOTE) README describes the wrong lock primitive

- Claim: `README.md:115`, `README.md:1711`, and `README.md:2180-2214` describe `flock()` for locking. The code uses `fcntl` record locks (`cas.c:498-505`). `README.md:901` describes the writable lock as exclusive.
- Lines: `README.md:115`, `:901`, `:909`, `:1711`, `:2180`, `:2214`, `cas.c:498-505`.
- Scenario: a reader trusts the README on NFS or on a filesystem where `flock` and `fcntl` differ. The two are not interchangeable across processes and file systems.
- Falsifier: `grep -n "flock" cas.c` returns no match and `grep -n "F_SETLKW" cas.c` returns one match. Finding stands while both hold.
- Fix shape: update the README to name `fcntl` record locks, or switch the code (see H-001).

### H-021 (NOTE) `valid_hash` and `cas_open` dereference a NULL hash

- Claim: `valid_hash(NULL)` calls `strlen(NULL)` (`cas.c:378`). `cas_open_object` logs the hash (`:807`) and then calls `valid_hash` (`:809`). `cas_valid_hash` is public and has the same issue. The header does not document a NULL hash as invalid.
- Lines: `cas.c:375-379`, `:807-809`, `:1713-1717`.
- Scenario: a caller passes an unset or NULL hash from a CLI option. The process crashes.
- Falsifier: `cas_open(store, &cf, NULL)`. Discriminating: current code segfaults. A fixed version returns `CAS_ERR`. A return code falsifies the finding.
- Fix shape: `if (!hash) return 0;` in `valid_hash`.

### Also checked and not a finding

- `cas_put_object_z`: the `len * min_savings_pct` product (`cas.c:1355`) cannot overflow, because `malloc(len)` (`:1345`) has already succeeded. `len - min_savings` cannot underflow, because `min_savings <= len`. Not a finding.
- `cas_new_ro` on a missing depot returns NULL and creates nothing (probe R1). Matches the comment at `cas.c:550-554`. Not a finding.

## What holds

- Loose-object open order: `open` then `fstat` (`cas.c:825-832`, `:940-947`), then the size check (`:842-845`, `:957-960`), then `mmap` (`:849`, `:964`). The fd is used throughout, so there is no path-based TOCTOU between stat and map. A zero-length or truncated file (below 64 bytes) is rejected before any map or trailer read.
- Trailer parsing never reads outside the mapped region: trailer offset is `filesz - 64` with `filesz >= 64` (`:859-861`, `:970-972`). The size cap of 1 GiB (`:842`) keeps the `off_t` to `size_t` cast in range.
- `parse_header` (`cas.c:693-741`): NUL search limited to `min(hdrsz, 32)` (`:698-699`). Length digits only (`:723-724`). Overflow detected by `len < prev` and a 1 GiB cap (`:727-734`). Type copy bounded by `typelen + 1 > type_bufsz` (`:711-713`).
- Compressed decode bounds (`cas-codec.c:216-219`): plaintext cap 100 MiB and expansion ratio 256 bound the allocation from a crafted header. Raw objects must have `region_size == plaintext_len` (`cas-codec.c:181-187`).
- Path building: every `snprintf` result is checked against the buffer size (`cas.c:443-447`, `:459-463`, `:483-486`, `:567-568`, `:602-604`, `:1068-1070`, `:1171-1173`, `:1263-1265`). Overlong paths return `CAS_ERR` or are skipped (`cas_foreach` at `:1429-1432`).
- `validate_basedir` rejects a `..` path component (`cas.c:412-418`). `realpath` allocates its own buffer, so `PATH_MAX` overflow cannot happen (`:424`, `:428`).
- Temp files are created with `mkstemp` in the bucket directory, so the final `rename` stays on one filesystem. Data is `fsync`ed before rename (`:1106`, `:1205`, `:1298`). A failed write unlinks the temp file on every path (`:1083-1088`, `:1100-1103`, `:1278-1282`, `:1292-1295`).
- `cas_foreach` ignores `.cas.*` temp names (the `valid_hash` filter at `:1442`).
- `cas_remove` maps `ENOENT` to `CAS_ENOTFOUND` and any other error to `CAS_EIO` (`:1624-1625`).
- `cas_hex_decode` bounds checks: even length and `hexlen / 2 <= outsz` (`:1690-1691`), digit validation per nibble (`:1696-1706`).
- Lock fd cleanup on the failure path closes the fd (`cas.c:505-508`), so a failed `cas_new` does not leak it.
- `cas_new_ro` does not create or `mkdir` the depot (`cas.c:555-556`), and returns NULL on a missing depot (probe R1).
- `cas_close` clears `_release` before calling it, so a double close is a no-op (`cas.c:1015-1019`).
- Compression policy bounds (`cas.c:162-163`) reject `min_savings_pct` outside 1 to 99.

## Gaps

- Not run: the full `make test` suite, ASan, UBSan, and gcov (these are outside this review's falsifier method).
- Not run: H-007 (crash-window test), H-011 compressed case (needs MINIZ build and a 101 MiB buffer), H-012 dedup strace, H-018 SIGBUS test, H-019 `/proc` fd listing, H-014 symlink behaviour check.
- Not covered in depth: `cas-pack.c` (only the call sites of `cas_open_loose_raw` and `cas_put_object_at` were read), `cas-tree.c` (only the `cas_put_object_at` call sites), `cas-gc.c`, `cas-codec.c` beyond the region decode and encode bounds, `cas-codec-miniz.c`, `cas-sign.c`, and `examples/` other than `cas-fetch.c`.
- Durability on real power loss was not tested. H-012 rests on the strace trace and the code, not on a crash.
- Probes ran as uid 1000. Permission-based falsifiers (F1, H-003) would behave differently as root.
- The lock findings (H-001, H-002) were run on Linux with `fcntl` record locks. Other platforms were not checked.
- H-006 and H-010 are documented contract conflicts that the owner must resolve. The code cannot settle which reading is intended.

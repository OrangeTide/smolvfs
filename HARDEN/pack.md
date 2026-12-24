# HARDEN round: PACK surface

## 1. Header

- Surface: PACK (packfile reader, bundle import, packfile writer, reclaim).
- Commit: 6a6df6b
- Files: cas-pack.c, cas-pack.h
- Cross-referenced (read only): FORMAT.md (Packfile, Bundles and interoperation), cas-tree.c (cas_tree_check_object, htree_verify), cas-codec.c (cas_codec_region_decode), cas.c (cas_foreach, cas_put_object_at, store->pack open and reload), castool.c (import-pack).
- Method: static reading. No probe was built or run. Every Judged falsifier is marked "reasoned, not run".
- Nothing in the repo was edited.

## 2. Observed

Open path (cas-pack.c):
- 187-192: `filesz = (size_t)sb.st_size`; reject when `filesz < CAS_PACK_BLOCK`.
- 194: whole file mapped PROT_READ, MAP_PRIVATE. The fd is closed at 196.
- 200-209: footer is the last 64 bytes; magic compared to CAS_PACK_FOOTER_MAGIC_V1.
- 211: `count = load_le64(ft + 8)`, unvalidated.
- 212: `index_size = (size_t)count * CAS_PACK_BLOCK`. Cast happens before the multiply.
- 213: `tail_size = index_size + CAS_PACK_BLOCK`. No overflow check.
- 215-218: `if (tail_size > filesz)` reject. This is the only bound on count.
- 220-221: `index = map + filesz - tail_size`.
- 223-228: `check_len = index_size + 16`; `cas_digest(index, check_len, expected)`; compared to footer bytes 16..47. Digest is unkeyed BLAKE2b-256 (cas.c:1652-1658).
- 242: `entry_count = count` stored, with no further check against index_size.

Lookup and entry access:
- 265-278: `find_entry` binary search over `[0, entry_count)`; entry address `index + mid * CAS_PACK_BLOCK`. No check on entry_count itself.
- 298-301 (pack_raw_region), 348-351 (cas_pack_lookup), 473-476 (cas_pack_fsck): `trailer_off = load_le64(e + 32)`; guard is `if (trailer_off + CAS_PACK_BLOCK > pack->maplen)`. The sum is uint64_t and can wrap.
- 303-305, 353-355, 478-480: trailer pointer is `map + trailer_off`.
- 310-312 (pack_raw_region), 371-374 (cas_pack_lookup): `parse_header` on the trailer header.
- 314-321 (pack_raw_region), 379-383 (lookup): `rsize = stored ? stored : content_len`; guard `rsize > trailer_off`. Region is `map + trailer_off - rsize`.
- 361-366 (lookup) and 488-496 (fsck): trailer magic must be v1 or v2.
- 306-322 (pack_raw_region): no trailer magic check. The trailer is `memcpy`'d into `tr` and returned.
- 396-398 (lookup): `cas_codec_region_decode(region, region_size, framed, content_len, ...)`.
- 515-521 (fsck): region-size bound before decode.

Header parsing:
- cas-pack.c:90: `limit = min(hdrsz, 32)`, nul search bounded to 32 bytes.
- 114-122: decimal length loop. Overflow test is `if (len < prev) return CAS_ERR;` after `len = len*10 + digit`. This catches a wrap only when the result is smaller than the previous value.

Import (trust boundary):
- 586-657 (import_one): lookup (593), then `reencoded = cas_type_is_reencoded(type)` (611).
- 613-618: with `verify`, `verify(type, cf.data, cf.len, hash)` must return CAS_OK, else refuse (ic->rc = CAS_ERR).
- 619-622: without verify, a re-encoded type is refused.
- 623-632: without verify, `cas_hash_object(type, data, len)` must equal the claimed hash.
- 634-646: store. Re-encoded objects go to `cas_put_object_at(..., hash)` (stored at the claimed address). Others go to `cas_put_object_z` (stored at computed address).
- 659-681 (cas_pack_import): `cas_pack_foreach` return value ignored (672). Failure is reported through ic.rc (674-675).
- cas-tree.c:1569-1592 (cas_tree_check_object): htree goes to `htree_verify(data, len, hash)`. Other types must hash to the claimed address. Type "tree" also goes through `tree_text_verify`.
- castool.c:1115-1119: import-pack passes cas_tree_check_object as verify.

Reclaim:
- 1054-1076 (reclaimable): `cas_pack_lookup` must succeed. If `cas_type_is_reencoded(type)`, `ok = 1` (1065-1067) with no hash check. Otherwise `cas_hash_object` must match hex (1070-1071).
- 1109-1120: loose copy removed for each object where `reclaimable` is nonzero.
- 1078-1084: a pack that fails to open means nothing is reclaimed, CAS_OK returned.
- The pack checksum covers index bytes and footer[0..16] only (223-228, cas-pack.h:50-52, cas-pack.h:118-119). Object data regions are not covered by any checksum in the pack.

Writer:
- 730-748 (pack_create): `old = cas_pack_open(path)`. Collection: `cas_foreach(store, collect_hash, &hl)` (740) and `cas_pack_foreach(old, collect_hash, &hl)` (742). Return values ignored.
- 693-713 (collect_hash): realloc failure returns -1. cas.c:1446 (cas_foreach) stops iterating on nonzero callback return.
- 744-748: `hl.count == 0` returns CAS_OK with no file written.
- 765-769 (comment): "If the filter drops every object, leave the existing pack in place".
- 774-795: keep filter. If `hl.count == 0` after filtering, return CAS_OK (790-794). No file is written.
- 832-843: copy source is loose copy when present (cas_open_loose_raw), else `pack_raw_region(old, ...)`. The old-pack copy is not hash-checked.
- 876-879: `framed_in` is derived from the v2 magic only.
- 888-914: policy compresses raw (unframed) regions. v2 magic is set on success.
- 945-951: index entry records stored_size as 0 when emit_size equals content_len.
- 959-1013: index, footer, checksum, write. 1009-1013 fsync; 1017 rename; 1023 fsync parent dir.

Header contracts (cas-pack.h):
- 154-156: `cas_pack_create`: "If the store is empty, returns CAS_OK without creating a file."
- 176-191: `cas_pack_create_filtered`: "If every object is dropped, an empty pack is written."
- 196-210: `cas_pack_reclaim` contract.
- 214-218: lookup data may point into the mmap; cas_close is a no-op for that case.
- 248-256: verify contract.
- 258-287: import contract. Pass NULL only when no re-encoded content is expected. A re-encoded object is refused in that case.

FORMAT.md:
- 113-117: "An internal checksum is never an integrity check... neither resists forgery, and neither may stand in for verification against the address."
- 188-240: packfile layout. Index entry and footer field tables. "A reader validates the checksum before trusting the index." Object payload integrity is "separately checked per object by re-hashing against the index hash".
- 242-255: reading procedure, step 3 "Verify the footer checksum over index || footer[0:16]".
- 611-628: bundle consumer rules. Re-hash self-addressed objects; store htree verbatim at its index address without re-hash ("see Re-encoded, above"); skip objects already held.

Codec bounds (cas-codec.c:174 onward, read only):
- v1 (unframed): requires `region_size == plaintext_len`.
- v2: `payload_len == 0`, `plaintext_len > CAS_CODEC_MAX_PLAINTEXT`, or `plaintext_len / payload_len > CAS_CODEC_MAX_RATIO` all reject (cas-codec.h:154-158 sets 100 MiB and 256).

Store (cas.c):
- 567-575: store opens pack.dat at store open.
- 602-614 (cas_reload_pack): new handle opened, old closed.

## 3. Judged

### H-001 BLOCK: packfile footer count wraps index_size and tail_size, bypassing the file-size bound

- Claim: cas_pack_open accepts a footer count whose `count * 64` or `index_size + 64` wraps, so the `tail_size > filesz` guard passes for an impossible count. An attacker with a crafted pack or bundle reaches out-of-bounds reads or a crash at open time.
- Lines: cas-pack.c:211-218 (count, index_size, tail_size, guard), 223-228 (checksum over wrapped length), 242, 265-278 (find_entry trusts entry_count). Reachable from castool.c:1106 (import-pack opens the bundle).
- Scenario, reasoned, not run:
  - count = 2^58 - 1: index_size = 2^64 - 64 (wraps from count*64 on 64-bit), tail_size = 0 after `+ 64`. Guard passes. index = map + filesz. check_len = 2^64 - 48. cas_digest reads from one past the mapping for an enormous length. Expected result: SIGSEGV at open.
  - count = 2^58 + 1: index_size = 64, tail_size = 128. For a 128-byte file, the guard passes, and the open succeeds with entry_count = 2^58 + 1. Any later find_entry or foreach then reads `index + mid*64` far beyond the mapping.
  - On a 32-bit build, `(size_t)count` truncates before the multiply, so count = 2^26 gives index_size = 0 with a 64-byte tail.
  - The checksum is unkeyed BLAKE2b, so the attacker can compute it (FORMAT.md:113-117 says checksums do not resist forgery).
- Falsifier: build a 128-byte file in /tmp (not in the repo):
  - bytes 0..63: zero (one dummy index entry).
  - bytes 64..127: footer = magic `CB 50 4B 46 AA 01 00 00` || count little-endian `01 00 00 00 00 00 00 04` (2^58+1) || checksum (32 bytes) || 16 zero bytes.
  - checksum = `b2sum -l 256` over bytes 0..63 concatenated with bytes 64..79.
  - Then run `cas_pack_open(path) == NULL` as the check. Pass means the finding is wrong. Current code returns a non-NULL handle.
  - Second file: count = `ff ff ff ff ff ff ff 03` (2^58-1). Pass means open returns NULL with no fault. Current code faults.
- Fix shape: reject `count > (filesz - CAS_PACK_BLOCK) / CAS_PACK_BLOCK` before any multiply. Compute with division, not multiply. Do the same for the 32-bit cast by checking count against SIZE_MAX / CAS_PACK_BLOCK.

### H-002 BLOCK: trailer offset check wraps, allowing reads before the mapping

- Claim: the guard `trailer_off + CAS_PACK_BLOCK > pack->maplen` is evaluated in uint64_t. For trailer_off in [2^64-64, 2^64), the sum wraps to [0, 63], which is below maplen, so the guard passes. The pointer `map + trailer_off` then lies before the mapping.
- Lines: cas-pack.c:298-305 (pack_raw_region), 348-355 (lookup), 473-480 (fsck), trailer pointer then read at 353 and 478. Index entries are attacker-controlled bytes (only the checksum covers them, and that is forgeable).
- Scenario, reasoned, not run: a bundle index entry with offset 0xFFFFFFFFFFFFFFC0. For a hash that matches the entry, cas_pack_lookup reads the trailer 64 bytes before map. Import of that bundle reaches this via cas_pack_foreach, then import_one, then cas_pack_lookup (cas-pack.c:672, 593).
- Falsifier: take a one-object pack from cas_pack_create. Overwrite the index entry's offset field (bytes 32..39 of the index entry) with `C0 FF FF FF FF FF FF FF`. Recompute the footer checksum over index || footer[0:16] with `b2sum -l 256` and write it back into footer bytes 16..47. Then `cas_pack_lookup(pack, ...)` must return CAS_ERR for that hash, and `cas_pack_fsck` must report CAS_FSCK_IOERR for that entry. Pass means the finding is wrong. Current code reads map-64 (SIGSEGV or garbage), so the falsifier discriminates.
- Fix shape: `if (trailer_off > pack->maplen - CAS_PACK_BLOCK) return CAS_ERR;` (maplen is at least 64 by the open guard). Apply at all three sites, or add a single helper that does it.

### H-003 HOLD: reclaim deletes a loose htree on decode success alone, while the pack data region is unchecked

- Claim: reclaimable() accepts a re-encoded object (htree) from the pack on successful decode without any content check. The pack has no checksum over object data, and a raw htree is returned verbatim. A bit flip in the pack copy therefore lets cas_pack_reclaim delete the only good loose copy.
- Lines: cas-pack.c:1065-1067 (ok = 1 for reencoded), 1109-1120 (removal), 223-228 and cas-pack.h:50-52 (checksum covers index only). htree_verify exists (cas-tree.c:1489) and could confirm the address but cas-pack.c does not call it (layering, cas-pack.h:186-188).
- Scenario, reasoned, not run: store has an htree H loose. cas_pack_create folds H into pack.dat as a raw v1 region (from_loose path, cas-pack.c:843-846). One byte inside H's data region in pack.dat is flipped. Footer checksum is unaffected. cas_pack_reclaim: cas_pack_lookup returns CAS_OK (v1 raw, length matches, no check), reclaimable returns 1, loose H is unlinked. Remaining copy is corrupt. Same outcome in the other order: once loose is gone, pack_create carries the corrupt bytes forward (cas-pack.c:848-849, no hash check).
- Falsifier: depot with htree H loose and a pack from cas_pack_create containing H as a raw region. Flip one byte at offset trailer_off - 1 of H's entry (trailer_off from the index entry at bytes 32..39). Footer checksum is not recomputed (it does not cover data). Call cas_pack_reclaim. Pass means the loose file for H still exists after the call. Current code removes it, so the falsifier discriminates.
- Fix shape: pass a per-type verifier into the reclaim path (the tree layer's htree_verify, as cas_pack_import does with verify), or refuse to reclaim a re-encoded object unless its pack copy verifies. Add a scrub step before reclaim.

### H-004 BLOCK: cas_pack_create_filtered writes no pack when keep drops everything, contrary to its header

- Claim: cas-pack.h:185 promises "If every object is dropped, an empty pack is written." The code returns CAS_OK without writing when the filtered count is zero (cas-pack.c:790-794), and also when no objects are collected (744-748). It is a broken documented promise. Per the coordinator's rule, a broken promise is BLOCK. Impact is retention of unreachable objects, not loss.
- Lines: cas-pack.h:184-185 (promise), cas-pack.c:790-794 (behavior), cas-pack.c:765-769 (comment that contradicts the header).
- Falsifier: fresh depot with one loose blob B, no pack.dat. Call `cas_pack_create_filtered(store, path, CAS_COMPRESS_NEVER, CAS_CODEC_NONE, keep_none, NULL)` where keep_none returns 0. Pass requires: pack file exists at path and `cas_pack_open(path)` is non-NULL with `cas_pack_count == 0`. Current code leaves no file at path.
- Fix shape: either update the header to match (no pack, existing pack kept) or write a zero-entry pack. The cas_tree_gc_pack caller (cas-gc.c:357 area) should be checked for which behavior it relies on.

### H-005 WARN: in-place shrink of pack.dat causes SIGBUS on access

- Claim: the pack is mapped once at open with the size at open time, and read lazily. Truncation of the same inode after open makes accesses past the new EOF fault with SIGBUS. No re-check of size, no fstat before access. Renames are safe (old inode kept), so this needs in-place modification by a local writer.
- Lines: cas-pack.c:182-194 (fstat then mmap, no later check), 265-278 and 298-301 (access to index and trailers).
- Falsifier: process A opens depot pack.dat and keeps the pack handle. Process B runs `truncate -s 64 pack.dat` on the same file. Process A calls `cas_pack_exists(pack, h)` for a hash h that was present. Pass means A returns 0 or an error without a signal. Current code dies with SIGBUS (reasoned, not run; reading the index tail beyond EOF).
- Fix shape: take a shared lock or re-stat and compare before use; or copy the index into heap memory at open (the index is small, count * 64 bytes) and verify object regions with a bounds check against a fresh fstat. Coordinate with the depot lock.

### H-006 WARN: pack_create carries forward a trailer whose magic it never validated

- Claim: pack_raw_region does not check the trailer magic (cas-pack.c:306-322). pack_create then copies any 64-byte trailer verbatim (pack_create 876-879 sets framed_in = 0 for unknown magic). The new pack contains an entry that cas_pack_lookup rejects forever (361-366), and no warning is raised at repack time.
- Lines: cas-pack.c:288-324, 843-849, 876-879, 917-945, 361-366.
- Falsifier: pack P1 from cas_pack_create with an object X only in the pack (no loose copy). Overwrite the 8-byte trailer magic of X's trailer with zeros (trailer is not covered by the checksum, so no recompute). Call `cas_pack_create(store, P1)` again. Pass means the call returns non-OK or the new pack lacks X. Current code returns CAS_OK and the new pack has X, and `cas_pack_lookup(new, X)` returns CAS_ERR (reasoned).
- Fix shape: call the same magic and header check in pack_raw_region as lookup does, and drop or fail on mismatch.

### H-007 NOTE: parse_header length overflow check is incomplete

- Claim: the overflow test `len < prev` misses a wrap where the wrapped value is still larger than the previous value. Header length of 20 digits starting "25000000000000000000" wraps to 6553255926290448384 (verified by arithmetic: 25e18 * 10 mod 2^64). parse_header accepts it. Every downstream consumer currently rejects the value (v1 region_size must be <= trailer_off; v2 plaintext_len must be <= CAS_CODEC_MAX_PLAINTEXT), so no memory effect.
- Lines: cas-pack.c:114-122, cas-pack.c:90 (32-byte search limit).
- Falsifier: static function, so a probe that `#include "cas-pack.c"` and calls `parse_header("blob 25000000000000000000", 56, ...)` must return CAS_ERR. Current returns CAS_OK with len 6553255926290448384 (reasoned, not run).
- Fix shape: `if (len > (SIZE_MAX - digit) / 10) return CAS_ERR;` before the multiply, or cap digit count at 19 for 64-bit.

### H-008 NOTE: st_size truncated to size_t on 32-bit

- Claim: `filesz = (size_t)sb.st_size` truncates files larger than SIZE_MAX. The mapping then covers only the low part of the file and the footer is read from there. No memory fault (the mapped prefix is self-consistent), but a valid large pack is treated as a different, smaller file, and an attacker-chosen file size can select which prefix is parsed.
- Lines: cas-pack.c:187, 194, 200-201.
- Falsifier: 32-bit build. Create a file of 2^32 + 4096 bytes whose first 4096 bytes form a valid pack. cas_pack_open must return NULL (file is too large to map). Current code returns the prefix pack. Reasoned, not run.
- Fix shape: `if ((uintmax_t)sb.st_size > SIZE_MAX) { close; return NULL; }` before the cast.

### H-009 NOTE: pack_create ignores cas_foreach failure and silently writes a partial pack

- Claim: collect_hash returns -1 on realloc failure. cas.c:1446 stops iterating, cas_foreach returns, and pack_create ignores the result (740). The pack is written from the partial list with CAS_OK. Objects not collected are not in the pack, but they remain loose (reclaim only removes objects the pack verifiably holds), so no data is lost. The caller is told success.
- Lines: cas-pack.c:693-713, 740-742, cas.c:1446.
- Falsifier: run cas_pack_create on a depot with more loose objects than the initial hash-list capacity (64), with realloc made to fail after the first growth (LD_PRELOAD shim, under /tmp). Pass means pack_create returns non-OK. Current returns CAS_OK with entry_count below the loose object count (reasoned, not run).
- Fix shape: check the return of cas_foreach and cas_pack_foreach in pack_create; unlink tmp and return CAS_ENOMEM.

## 4. What holds

- Footer magic is checked before any footer field is used, and the file must be at least one block long (cas-pack.c:189-209).
- For counts whose products do not wrap, the index-plus-footer must fit inside the file before the index pointer is formed (215-221). The checksum is computed over the exact index region and footer prefix (223-228).
- Per-object region bounds: stored or content length must not exceed the trailer offset (314-321, 379-383, 515-521). The region is then inside the mapping, for trailer offsets that do not wrap (see H-002).
- Trailer magic is checked on lookup and fsck (361-366, 488-496). The header is parsed with a bounded nul search (90) and a type length bound (103-105).
- Codec bounds: v1 requires stored length to equal plaintext length; v2 bounds plaintext length by a 100 MiB ceiling and a 256:1 expansion ratio before allocation (cas-codec.c:174 onward, cas-codec.h:154-158).
- Find-entry returns only an entry whose hash equals the search key (265-278), so a forged index entry cannot make a hash resolve to a different object at the index level.
- Import admission: for each object, either the caller's verifier (castool uses cas_tree_check_object) or the built-in check must pass before any write (613-632). Self-addressed types must hash to the claimed address. htree goes through htree_verify in cas_tree_check_object (cas-tree.c:1575-1576). A re-encoded type is refused when no verifier is given (619-622). An object whose bytes do not match its claimed address is refused before the store call (624-631, 613-618).
- Imported objects are written under the verified address, and cas_put_object_at skips objects already present (FORMAT.md:627 expects this; cas.c:1158-1161 region).
- Reclaim removes a loose copy only after the pack copy re-hashes to its address (non-re-encoded types, 1070-1071), and it does nothing when the pack fails to open (1086-1093).
- Packfile writes are fsynced before rename, and the directory is fsynced after (1009-1023).
- Struct sizes are asserted at compile time (cas-pack.h:132-137). All 64-bit fields in the index and footer are read through little-endian helpers, not struct casts, so unaligned access does not occur (cas-pack.c:30-39, 68-83).
- On 64-bit, index_size and tail_size are safe for every count that does not wrap, and the wrap cases are the ones in H-001.

## Gaps

- No probe was built or run. All falsifiers are reasoned or written as exact steps.
- Not read: cas-codec-miniz.c (whether the decoder honors its output capacity), cas_open_loose_raw and cas_put_object_z internals, htree_parse_dir and htree_verify bounds (cas-tree.c:1489 onward), cas-gc.c (what cas_tree_gc_pack expects from an empty filtered pack, relevant to H-004), and the depot lock that serializes pack_create against reclaim.
- The 32-bit findings (H-001 variant, H-008) assume a 32-bit build target that was not inspected.

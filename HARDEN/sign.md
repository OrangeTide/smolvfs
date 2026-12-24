# HARDEN round: SIGN and TOPIC

Surface: SIGN+TOPIC
Commit: 6a6df6b
Files: cas-sign.c, cas-sign.h, cas-sign-monocypher.c, cas-topic.c, cas-topic.h
Reviewer: read-only HARDEN pass. Nothing in the repo was edited. The only file written is this report. Probes were compiled and run from the session scratchpad.

Context read for the contracts: FORMAT.md "Version record" (around line 471), cas-sign.h, cas-topic.h, cas-gc.c mark_vchain (lines 166-220), cas-tree.h ref APIs, Makefile lines 45-56 (CAS_WITH_MONOCYPHER), cas.h (CAS_HASH_LEN 32), third_party/monocypher.c (crypto_eddsa_sign, lines 2303-2336).

---

## 2. Observed

Facts only, with file:line.

- O-1. cas-sign.c:23-38. The backend is chosen by macro. `CAS_SIGN_USER` selects an empty branch: no `SIGN_BACKEND_*` macro is defined. `CAS_WITH_MONOCYPHER` (line 25) defines the three macros. Preprocessing with `-DCAS_SIGN_USER` produced zero `SIGN_BACKEND_` definitions (probe run).
- O-2. cas-sign.h:52-56 documents `#define CAS_SIGN_USER(X) X(my_sign, my_check)` as the application hook. The X-macro takes two names (sign, check) and has no keypair entry. cas-sign.c never invokes a `CAS_SIGN_USER(...)` macro.
- O-3. cas-sign.c:40-48, 77-83, 167-172, 215-224. Without a backend: `cas_sign_available()` returns 0, `cas_sign_key_pair` returns CAS_SIGN_ENOBACKEND, encode returns ENOBACKEND, decode parses and then returns ENOBACKEND. No path returns CAS_OK without a verifier.
- O-4. cas-sign.c:176-213. `cas_vrec_decode` order: length (179), magic (181), reserved zero (187-190), copy topic_id and pubkey (192-193), binding `cas_sign_topic_id(expect, pubkey)` vs topic_id (199-203), then seq, timestamp, root, prev written into `out` (205-213), then signature check (215-218). The binding is checked before the signature. Fixed length 216 is checked at 179.
- O-5. cas-sign.c:227-243. `cas_vrec_refs` checks length and magic, then hex-encodes root and prev. It checks neither reserved bytes nor topic binding nor signature. Its only caller is cas-gc.c:209 (`mark_vchain`).
- O-6. cas-gc.c:134-136. `mark_tree` dispatches a `vrec`-typed object to `mark_vchain`. cas-gc.c:175-219 walks `prev` until empty or until the hash set already contains the address. cas-gc.c:214 calls `mark_tree(root)` on the unverified root. cas-gc.c:114-120: a missing tree object is a sparse boundary and returns CAS_OK.
- O-7. cas-sign.c:317-360 `cas_vchain_walk`. Head is loaded and verified (326). Loop: callback (334), stop if `v.seq <= stop_seq` or no prev (337-338), load prev (342), ENOTFOUND becomes EINCOMPLETE (343-344), topic match (352-353), `prev.seq + 1 == v.seq` (354-355), then step (357-358). Walk only follows prev when `v.seq > stop_seq >= 0`, so `v.seq >= 1` and `prev.seq = v.seq - 1` never wraps.
- O-8. cas-sign.c:273-293 `cas_vrec_succeeds`. Order: topic (270), `cand.seq < cur.seq` gives ESTALE (273), equal seq gives ESTALE only for an identical record, else EFORK (276-284), `cur.seq + 1` requires `prev == cur_addr` (287-289), else EGAP (293).
- O-9. cas-topic.c:82-111 `cas_topic_head`: a missing ref returns CAS_ENOTFOUND from `cas_tree_ref_read`. A ref that exists but whose record object is absent also returns CAS_ENOTFOUND, from `load_record` via `cas_open_object` (cas.c:816-828 maps a missing object to CAS_ENOTFOUND).
- O-10. cas-topic.c:131-135 `cas_topic_publish`: `rc != CAS_OK && rc != CAS_ENOTFOUND` returns; ENOTFOUND sets `have_cur = 0`. The candidate is then checked with `cas_vrec_succeeds(NULL, NULL, cand)`, which accepts any valid record (cas-sign.c:264-266).
- O-11. cas-topic.c:131-160: the head is read (131) and checked (137) outside any ref lock. `cas_tree_ref_commit(ct, name, root, comment)` (cas-tree.h:121-122) takes no expected-old value. The commit takes a flock on `<ref>.lock` (cas-tree.c around 996-1015), which serializes writers but does not span the read-check-write sequence.
- O-12. cas-sign.c:132-173 `cas_vrec_encode` never compares `v->pubkey` with `sk[32..63]`. The header (cas-sign.h:194-199) says "pubkey must match sk". Only the root and prev hex are validated (139-142).
- O-13. cas-sign.c:424 open with `O_CREAT|O_EXCL` and mode 0600. cas-sign.c:421-423 explains that 0600 is set at creation, not by chmod. Write failure unlinks the file (440-455).
- O-14. cas-sign.c:472-484 `cas_sign_key_load`: `stat(path)` (472) follows symlinks. Mode check `st.st_mode & 0077` (478). Then `fopen(path)` (481). No check that the file is a regular file, and no `fstat` on the opened descriptor.
- O-15. cas-sign.c:490-507 parse: magic line, then hex line of exactly 64 characters, then `cas_hex_decode` to 32 bytes. Format matches the header (cas-sign.h:121-122) and the `CAS_SIGN_KEY_MAGIC` string (cas-sign.h:136).
- O-16. cas-sign.c:402-419 generate: seed from /dev/urandom (380-391), seed and sk are wiped with volatile stores (wipe at 370-377). cas-sign.c never writes to a depot: no call into cas_put/cas_tree_put from this file except cas-topic.c:152, which stores only the public record bytes.
- O-17. cas-sign-monocypher.c:23-57 wraps `crypto_eddsa_key_pair`, `crypto_eddsa_sign`, `crypto_eddsa_check`. third_party/monocypher.c:2303-2336 `crypto_eddsa_sign` and `crypto_eddsa_check` derive `a` with `crypto_blake2b(a, 64, ...)` and reduce with `hash_reduce`, which is BLAKE2b-512. The scheme is therefore EdDSA with BLAKE2b, not SHA-512, matching cas-sign.h:39-49.
- O-18. cas-topic.c:113-161: decode first (122), then head (131), then `cas_vrec_succeeds` (137), then address (144), `cas_tree_put_checked` (152), then `cas_tree_ref_commit` (160). The ref moves last.
- O-19. cas-topic.c:104-106: `cas_topic_head` verifies the head record on every read, with a comment that calls this a deliberate exception to ATOLL A4.0.
- O-20. Callers of `cas_vrec_decode`: cas-topic.c:76 and :122, cas-sign.c:312 (vchain_load), and castool through topic/walk. All of them return on rc != CAS_OK, so none reads `out` after a failed decode. castool.c:1204-1269 handles key generate and load; not audited in this round.

## 3. Judged

Probe status: "run" means executed in the scratchpad against the 6a6df6b sources (compiled from source, linked with repo sources, no repo file touched). "reasoned, not run" means the falsifier is stated and was not executed.

### H-001 BLOCK: the documented CAS_SIGN_USER backend hook is not wired

- Claim: cas-sign.h documents an application-supplied backend through `CAS_SIGN_USER`. cas-sign.c has an empty branch for that macro and defines no `SIGN_BACKEND_*`, so a supplied backend is never dispatched. The build silently falls back to no backend.
- Lines: cas-sign.c:23-24; cas-sign.h:52-56 (promise), cas-sign.h:58-60.
- Scenario (run): `cc -E -dM -DCAS_SIGN_USER -I. cas-sign.c | grep -c SIGN_BACKEND_` gives 0. With a user backend, `cas_sign_available()` returns 0, so every verification path returns CAS_SIGN_ENOBACKEND. This fails closed, so no false pass. The defect is a broken interface promise, not a security hole.
- Falsifier (run, discriminating): compile cas-sign.c with `-DCAS_SIGN_USER` and stub `cas_sign_eddsa_sign`, `cas_sign_eddsa_check`, `cas_sign_eddsa_key_pair` (the names the monocypher branch uses). Passing (cas_sign_available() == 1) would falsify the claim. The preprocessor count of 0 is the observed result that supports the claim.
- Fix shape: either make the `CAS_SIGN_USER` branch define the three `SIGN_BACKEND_*` macros from the application's names, or delete the section and say that a different backend means editing cas-sign.c. The X-macro in the header takes two names, but three are needed (keypair is missing), so the header example is also wrong.

### H-002 HOLD: a head whose record object is missing lets publish roll the topic back

- Claim: `cas_topic_publish` treats "ref exists, head object missing" the same as "no ref". A lower-seq validly signed record is then accepted as a first head, so the ref regresses and ESTALE is bypassed.
- Lines: cas-topic.c:82-111 (ENOTFOUND from load_record), cas-topic.c:131-135 (ENOTFOUND sets have_cur = 0), cas-sign.c:264-266 (no current head means any valid record starts a head), cas.c:816-828 (missing object gives ENOTFOUND).
- Scenario (reasoned, not run): a subscriber holds head seq 9 in its ref. The seq 9 object is absent locally (partial sync, pruned mirror, or a damaged depot). An old signed record with seq 2 (publicly available from any earlier fetch) is published. `cas_topic_head` returns ENOTFOUND, `have_cur` is 0, `cas_vrec_succeeds(NULL, NULL, seq2)` returns CAS_OK, the record is stored, and the ref moves to seq 2. The guarantee in cas-sign.h:245-249 ("a signature is just as valid on a version the publisher has since replaced") is broken for this subscriber.
- Falsifier (reasoned, not run): with a monocypher build, publish seq 1 and seq 2 for a topic through `cas_topic_publish`, delete the seq 2 object file from the depot, then publish a seq 1 record signed by the same key. Passing (CAS_SIGN_ESTALE, ref unchanged) proves the claim wrong. Current code is predicted to return CAS_OK and move the ref to seq 1.
- Fix shape: make cas_topic_head return a distinct code (for example EINCOMPLETE) when the ref exists and its record is missing, and have publish refuse on it instead of treating it as no head. Only a ref that is truly absent should allow a first head.

### H-003 WARN: publish is check-then-set with no lock across the check

- Claim: two concurrent publishers both read the same head, both pass `cas_vrec_succeeds`, and the second commit overwrites the first without any EFORK or ESTALE. The EFORK alarm the header asks for (cas-topic.h:86-89, cas-sign.h:274-278) can be lost.
- Lines: cas-topic.c:131-160 (read, check, then commit with no lock held), cas-tree.h:121-122 (no expected-old argument), cas-tree.c around 996-1015 (flock serializes commit only).
- Scenario (reasoned, not run): key holder (or two local processes for the same topic) produce two distinct records at seq n+1, A and B. Both read head n at cas-topic.c:131. Both pass the check. A commits, then B commits. Final head is B, A is only in the log, and neither call reports EFORK. Serialized, the second call returns EFORK.
- Falsifier (reasoned, not run): run the two publishes serialized and expect the second to return CAS_SIGN_EFORK. Then force interleaving (both reads before either commit, using a test hook or a sleep between head read and commit). Passing (both OK with no EFORK) proves the race exists. The serialized run returning EFORK is the discriminating control; if the forced run also returns EFORK, the claim is wrong.
- Fix shape: hold the ref lock from the head read through ref_commit, or give cas_tree_ref_commit an expected-old address and fail when the ref has moved.

### H-004 NOTE: cas_vrec_decode writes fields into `out` before the signature check

- Claim: on EBADSIG (or ENOBACKEND) `out` already holds the unverified seq, timestamp, root, and prev. The header (cas-sign.h:205-210) says there is no unverified parse path, and this path is one in effect.
- Lines: cas-sign.c:205-213 write, cas-sign.c:215-224 check.
- Scenario (run): encode a record with seq 1, flip seq byte 0 by XOR 0x06 (seq becomes 7), decode into a zeroed struct. Result: rc = EBADSIG (-23), `seq_out` = 7.
- Falsifier (run, discriminating): the same probe with `out` left untouched on failure would show seq_out = 0. Observed 7 falsifies the "out untouched" hypothesis, so the claim holds. No current caller reads `out` after a failure (O-20), so there is no live leak.
- Fix shape: decode into a local struct and copy to `out` only when the signature check returns CAS_OK. The same applies to the binding check order, which is already correct.

### H-005 NOTE: cas_vrec_encode does not check that pubkey matches sk

- Claim: encode accepts a mismatched pubkey and secret and returns CAS_OK. The record is internally consistent for its topic_id but fails verification.
- Lines: cas-sign.c:132-173 (no comparison of `sk + 32` with `v->pubkey`), cas-sign.h:194-199 ("pubkey must match sk").
- Scenario (run): pubkey from seed B, secret from seed A. Encode returns 0. Decode returns EBADSIG (-23). A matching secret for seed B encodes and decodes with rc 0.
- Falsifier (run): if encode returned CAS_ERR for the mismatch, the claim would be wrong. Observed 0.
- Fix shape: derive pubkey from sk (or compare `sk + 32` to `v->pubkey`) and return CAS_ERR on mismatch. Fails safe today because verification rejects the record.

### H-006 NOTE: key load hangs on a FIFO and checks a path, not the opened file

- Claim: `cas_sign_key_load` accepts any non-group/other-readable path. A FIFO at the key path passes the mode check and blocks in fopen. The stat and fopen are separate path lookups, so the checked object and the opened object can differ.
- Lines: cas-sign.c:472-484.
- Scenario (run): `mkfifo -m 600` at the key path, then load. The process blocked until the 3 second timeout (exit 124).
- Falsifier (run, discriminating): a regular-file check plus fstat on the opened descriptor would return CAS_SIGN_EKEYFORM immediately. Blocking falsifies that fix, and the claim stands as observed. For the TOCTOU part, reasoned, not run: swapping the path to a 0644 file between stat and fopen is accepted by the current order only if the swap lands between those two calls. Falsifier: after fopen, fstat the descriptor and require a regular file with mode & 0077 == 0; the swapped file would then fail.
- Fix shape: open with O_NOFOLLOW (or O_NOFOLLOW plus O_NONBLOCK), fstat the descriptor, require S_ISREG and no group/other bits, then read.

### H-007 NOTE: a callback stop and a completed walk return the same code

- Claim: `cas_vchain_walk` returns CAS_OK both when it reached stop_seq and when the callback returned nonzero. A caller cannot tell an early stop from a full walk.
- Lines: cas-sign.c:334-335 (callback stop returns CAS_OK), cas-sign.c:337-338.
- Scenario (reasoned, not run): a caller that aborts after finding what it wanted sees CAS_OK for an incomplete walk.
- Falsifier (reasoned, not run): a callback that returns 1 on the head must produce a non-OK result if the walk is meant to report completeness. Passing (CAS_OK) confirms the ambiguity.
- Fix shape: return a distinct code (or an out-parameter) for callback stop.

### H-008 NOTE: GC marks an unverified root, so a ref-reachable record can abort GC

- Claim: `mark_vchain` passes the unverified root to `mark_tree`. If the root object exists but is not a tree, `mark_tree` returns an error and GC aborts. The record is reachable only through a local ref or ref log, so the trust impact is limited to local ref writers. The retention direction is sound (see What holds).
- Lines: cas-gc.c:209-214, cas-gc.c:114-120 (only ENOTFOUND is tolerated), cas-gc.c:134-136.
- Scenario (reasoned, not run): a local ref is pointed (by castool or a direct ref commit) at a record whose root names a blob. `cas_tree_gc` returns an error.
- Falsifier (reasoned, not run): build a depot with a ref whose log head is such a record and run `cas_tree_gc`. Passing (CAS_OK) proves the claim wrong.
- Fix shape: either treat a non-tree root in mark_vchain as a skipped boundary with a count, or verify the record before following it in GC and keep the unverified path only for retention of the head itself.

### What holds (checked, no finding)

- Bounds and termination of decode: length must be exactly 216 (cas-sign.c:179), magic is memcmp over the fixed 4 bytes (181), reserved 4 bytes must be zero (187-190) and sit inside the signed prefix [0, 152). Signature covers exactly bytes [0, 152) (cas-sign.c:216-217, cas-sign.h:183). Matches FORMAT.md lines 486-497.
- Binding before signature: topic_id equals BLAKE2b-256(pubkey) is checked before the signature (cas-sign.c:199-203), matching FORMAT.md:524-528. EBADBIND and EBADSIG are distinct codes.
- Signature scheme: the monocypher backend hashes with BLAKE2b-512 (third_party/monocypher.c:2303-2336, O-17), consistent with cas-sign.h:39-49. No SHA-512 path exists in the surface.
- No-backend safety: every verification and key path returns ENOBACKEND, never CAS_OK (O-3). The absent-verifier case cannot look like a pass.
- Key file permissions: creation is O_EXCL with mode 0600 at open (cas-sign.c:424), no existing key is replaced (EKEYEXISTS, cas-sign.c:427). Load rejects any group or other bit (cas-sign.c:478). Verified by the repo test flow in test_cas_sign.c:668-686 (read only, not run).
- Secret confinement: seed and secret bytes flow only into key_pair, encode, and the local file. cas-sign.c and cas-topic.c never call a depot write with sk or seed. The only depot write in this surface is the public record bytes (cas-topic.c:152).
- Chain walk termination: the walk only follows prev while `v.seq > stop_seq`, so `prev.seq = v.seq - 1` never wraps and seq strictly decreases to stop_seq (O-7). Independently, a hash cycle would need a fixed point of BLAKE2b, since each address covers its prev field. Both arguments in cas-sign.h:307-309 hold; the seq argument is the one that bounds the walk on a finite store.
- Seq monotonicity and EFORK: cas_vrec_succeeds orders its checks so `cur.seq + 1` cannot wrap (cur.seq = UINT64_MAX gives ESTALE for any cand.seq < cur.seq before the successor test). Equal seq with identical root, prev, and timestamp gives ESTALE, otherwise EFORK (O-8).
- Chain link checks in walk: predecessor's topic must match (cas-sign.c:352), and prev.seq + 1 must equal v.seq (354). EINCOMPLETE is returned only when the predecessor object is absent (343-344).
- Unverified refs for GC: cas_vrec_refs output reaches only cas-gc.c:209. The attacker can place any self-addressed object, but can make it reachable only through a local ref or ref log. A reachable predecessor cannot be substituted because its address is its hash. The retention direction (keep what a local ref names, even if the record no longer verifies) is sound. Nothing in the repo mistakes refs output for verified data: the only caller is GC, and it only uses the strings as addresses.
- Publish order: verify, check head, store, then move the ref (cas-topic.c:122-160). A crash after store leaves an unreferenced record, which GC collects, not a ref to a missing object.

---

## Gaps

- Not run: the full test suite (test_cas_sign.c, test_cas_topic.c), and the H-002 and H-003 falsifiers (they need a depot and an interleaving hook).
- Not read: castool.c key commands (1204-1269) and the topic CLI (1295-1422), so the secret-never-served claim is only verified inside this surface.
- Not verified: monocypher's crypto_eddsa_check rejection of non-canonical S and small-order points (malleability); the key_pair seed wipe claimed in cas-sign-monocypher.c:30-35.
- Not run: the no-backend build (without -DCAS_WITH_MONOCYPHER). The ENOBACKEND returns are read from code (O-3), not executed.
- Not checked: whether cas_open_object re-hashes object bytes on read. The chain walk's trust in record bytes depends on it (ATOLL A4.0).

# HARDEN: codec surface

Surface: CODEC (codec table, region decode, bundled DEFLATE via miniz).
Commit: 6a6df6b.
Files: cas-codec.c, cas-codec.h, cas-codec-miniz.c, third_party/miniz.c (used, not audited internally).
Nothing in the repo was edited. Probes ran only from /tmp/harden-codec.

## Observed

Facts about the code, with file:line.

- cas-codec.c:133-134 and cas-codec.c:199-200: the NONE path requires an exact length match (inlen == outlen for the wrapper, payload_len == plaintext_len for the framed region).
- cas-codec.c:141: an unknown or unsupported tag returns CAS_ETYPE from cas_codec_decode.
- cas-codec.c:198-204: framed NONE objects return the payload in place, no copy.
- cas-codec.c:206-211: when plaintext_len == 0 and the tag is not NONE, the function returns CAS_OK with *data = NULL. The tag is not looked up and the payload is not examined.
- cas-codec.c:216-219: the bound check is `payload_len == 0 || plaintext_len > CAS_CODEC_MAX_PLAINTEXT || plaintext_len / payload_len > CAS_CODEC_MAX_RATIO`. Integer division. Limits come from cas-codec.h:154-159 (100 MiB, 256).
- cas-codec.c:221: malloc(plaintext_len) runs before the tag is checked.
- cas-codec.c:226-227: the decode call goes through cas_codec_decode, which for a user or DEFLATE codec trusts the codec's return code. The wrapper does not compare any produced length (cas-codec.c:144 returns the codec result directly).
- cas-codec.c:229-236: after a successful decode, *len is set to plaintext_len. The wrapper never checks what the codec wrote.
- cas-codec-miniz.c:26-30: tinfl_decompress_mem_to_mem into a buffer of outlen, with TINFL_FLAG_PARSE_ZLIB_HEADER. Rejects when the return is the FAILED sentinel or when n != outlen (cas-codec-miniz.c:29).
- third_party/miniz.c:2968: the mem-to-mem wrapper returns FAILED unless the status is TINFL_STATUS_DONE. A full output buffer yields HAS_MORE_OUTPUT (third_party/miniz.c:540 comment, 2516-2791 returns), so output is capped at outlen. The function does not inspect how much input was consumed, so bytes after the end of the DEFLATE stream are ignored.
- cas-codec.c:21-30: the miniz codec is listed only under CAS_WITH_MINIZ. Without it, tag 'Z' is absent from the table.
- cas-codec.c:105-124: cas_codec_supported and cas_codec_can_encode both check the table; NONE is always true.
- cas-codec-miniz.c:37-40 (encode): tdefl_compress_mem_to_mem into the caller's capacity. A zero return is CAS_ERR. Output that does not fit is reported as failure.
- Makefile:37: MINIZ=1 sets -DCAS_WITH_MINIZ -DMINIZ_NO_STDIO for every object. cas-codec-miniz.c and cas-codec.c include no stdio.
- Encoder guards: cas.c:1342-1344 checks cas_codec_can_encode before encoding; cas-pack.c:892 does the same. cas.c:1349 and cas-pack.c:896 are the encode calls. The scratch buffer at cas-pack.c:893-894 is src_len+1 with the encode writing at offset 1 and capacity src_len, so the write stays in bounds.
- Callers: cas.c:899 (open path, rc != CAS_OK returns), cas.c:1546 (fsck, maps ETYPE to NOCODEC and ENOMEM to IOERR, otherwise CORRUPT), cas-pack.c:396 and cas-pack.c:529 (pack read and fsck paths).
- Contract for the decoder, cas-codec.h:78-84: "a decoder must produce exactly outlen bytes", returns CAS_ERR on a length mismatch.
- Address rule: FORMAT.md:72-76 defines the address as BLAKE2b-256 over the plaintext with the "type len\0" prefix, not the stored bytes. FORMAT.md:93-95 says the address does not depend on storage form. The review brief described the address as covering the stored bytes. This review follows FORMAT.md. See H-006.
- FORMAT.md:131-133: a reader that meets a tag without a decoder treats the object as unverifiable rather than corrupt.
- Existing tests: test_cas_codec.c covers NONE length mismatch, the absent ZSTD tag returning ETYPE with a nonzero length, and a DEFLATE round trip with a short expected length (CAS_ERR). No test covers zero-length compressed regions, the ratio bound, trailing payload bytes, or user codecs.

## Judged

### H-001 (WARN) Unknown tag allocates before the tag is rejected

- Claim: an object whose tag has no decoder still causes a malloc of up to plaintext_len (up to 100 MiB) before CAS_ETYPE is returned.
- Lines: cas-codec.c:221 (malloc), cas-codec.c:226 (decode), cas-codec.c:141 (ETYPE).
- Scenario: run. A framed region with tag 'Q', a 409601-byte region (400 KiB payload), and declared plaintext_len 100 MiB passes the ratio check (104857600 / 409600 = 256). Under `ulimit -v 65536` the call returns CAS_ENOMEM (-3), so the allocation happens before the tag is looked up. Without the limit the same call allocates 100 MiB and returns CAS_ETYPE (-5). The control with plaintext_len 1000 returns -5 as expected.
- Falsifier: `ulimit -v 65536; /tmp/harden-codec/probe 1` prints "P1 tag Q, pl=100MiB ... rc=-3". A fix that checks cas_codec_supported before malloc prints rc=-5 under the same limit. Passing (-5) proves the finding.
- Fix shape: resolve the tag (cas_codec_supported or codec_find) before the malloc at cas-codec.c:221, and return CAS_ETYPE from there.

### H-002 (WARN) Zero plaintext length skips tag and payload checks

- Claim: a framed region with a compressed tag and plaintext_len 0 returns CAS_OK whatever the payload is, and an unsupported tag also returns CAS_OK. The FORMAT.md rule for unknown tags is bypassed for empty objects, and the decoder accepts a payload that cannot be a valid stream.
- Lines: cas-codec.c:206-211.
- Scenario: run. Region "Z" followed by "xy", declared length 0, returns 0. Region "S" alone, declared length 0, returns 0. With declared length 5 the same "S" region returns -1 (CAS_ERR) because the length check at cas-codec.c:219 passes and the decode path fails. The tag is ignored when the length is 0.
- Falsifier: `/tmp/harden-codec/probe 3` prints rc=0 for "Z garbage, pl=0" and "S alone, pl=0". A decoder that rejects a compressed tag with plaintext_len 0 (the encoder never emits one: cas.c:1343 requires len >= min_size, cas-pack.c:888 requires src_len > 0) returns CAS_ERR for both. Passing with rc != 0 proves the finding.
- Fix shape: move the zero-length shortcut after the codec lookup. For a compressed tag with plaintext_len 0, return CAS_ERR (or CAS_ETYPE for an unsupported tag). Keep the NONE branch as is.

### H-003 (WARN) Expansion ratio is bypassed by trailing payload bytes

- Claim: CAS_CODEC_MAX_RATIO is enforced against the payload length, but the decoder ignores bytes after the end of the DEFLATE stream. An attacker pads a small stream with junk to reach the ratio floor and declares the full 100 MiB ceiling. The ratio is therefore not a bound on allocation or on work; only the absolute ceiling is.
- Lines: cas-codec.c:216-219 (ratio check on payload_len), cas-codec-miniz.c:26-31 and third_party/miniz.c:2968 (trailing input not checked).
- Scenario: run. A 100 MiB zero-filled stream compresses to 101864 bytes. Declared as 100 MiB with that payload, it is rejected (-1) by the ratio check. The same stream padded with 409600 junk bytes to 511464 bytes is accepted (rc=0), and the decode fills all 100 MiB. Cost to the attacker is 511 KB of input for 100 MiB of work per read.
- Falsifier: `/tmp/harden-codec/probe2 5` prints "no padding rc=-1" and "padded to 511464 bytes rc=0". A decoder that requires the stream to end exactly at payload_len (or that rejects trailing bytes) returns -1 for the padded case. Passing (rc=0) proves the finding.
- Fix shape: consume the DEFLATE stream with tinfl_decompress and require in_buf_size to equal inlen when status is DONE. Alternatively, drop the ratio claim from cas-codec.h:158 and document the 100 MiB ceiling as the only bound.

### H-004 (NOTE) Ratio check is off by one through integer division

- Claim: `plaintext_len / payload_len > 256` admits plaintext up to 257 * payload_len - 1, so the effective expansion is just under 257:1, not the 256:1 the header documents.
- Lines: cas-codec.c:218.
- Scenario: run. With a 400000-byte payload and declared length 102400001 (256.0000025:1), the ratio check passes and the call reaches malloc. Under `ulimit -v 65536` it returns -3 (ENOMEM). A strict multiplication check would return -1 before malloc.
- Falsifier: `ulimit -v 65536; /tmp/harden-codec/probe 2` prints rc=-3 for "pl=102400001". With `plaintext_len > payload_len * CAS_CODEC_MAX_RATIO` the same call prints rc=-1. Passing (rc=-1) proves the finding.
- Fix shape: compare `plaintext_len > payload_len * CAS_CODEC_MAX_RATIO`. payload_len is bounded by the mapped region, so the multiplication cannot overflow on 64-bit; add a guard if CAS_CODEC_MAX_RATIO is ever overridden to a large value.

### H-005 (WARN) User codec output length is not enforced

- Claim: cas_codec_region_decode trusts a CAS_CODEC_USER decoder to write outlen bytes and returns CAS_OK with *len = plaintext_len without checking. A decoder that returns success without writing leaves uninitialized heap bytes as the plaintext.
- Lines: cas-codec.c:226-236 (no post-check), cas-codec.h:78-84 (contract is documentation only), cas-codec.c:144 (result passed through).
- Scenario: run. A user codec (tag 'Q' = 81) whose decode returns CAS_OK and writes nothing: region "Q x" with declared length 16 returns rc=0, len=16, and a malloc'd buffer with unset contents. The read path at cas.c:899 uses the data without a hash check inside the codec. The built-in DEFLATE codec is not affected (H-003 aside); this is a property of the wrapper for application codecs. Severity WARN because the attacker does not choose the codec, but a buggy application codec silently yields wrong plaintext.
- Falsifier: `/tmp/harden-codec/probe3` (stub built with `-DCAS_CODEC_USER`) prints "rc=0 len=16". A wrapper that verifies the produced length returns CAS_ERR. Passing (rc=0) proves the finding.
- Fix shape: change cas_decode_fn to return the number of bytes produced, and have the wrapper compare it to outlen. Alternatively, zero the buffer before decode and state the rule in the header. The first is stronger.

### H-006 (NOTE) Address definition differs between the review brief and FORMAT.md

- Claim: the review brief described the address as BLAKE2b of the stored bytes. FORMAT.md:72-76 and FORMAT.md:93-95 define it as BLAKE2b over the plaintext with the type prefix, independent of storage. The code follows FORMAT.md only where the caller rehashes (cas.c:1546 fsck path rehashes the decoded plaintext, cas-pack.c:396 and 529 paths are not checked here).
- Lines: FORMAT.md:72-95; cas.c:1546 onward.
- Scenario: reasoned, not run. If the address covered stored bytes, trailing payload bytes (H-003) would be a malleability issue. Under the FORMAT.md definition they are only a DoS issue.
- Falsifier: not applicable to the code. The decision is for the author: confirm which definition is intended. If the stored-bytes definition is intended, FORMAT.md is wrong and H-003 gains severity.
- Fix shape: documentation or design decision, no code change in this surface.

### H-007 (OPP) Ratio and ceiling are per object, with no cumulative budget

- Claim: each object read may allocate up to 100 MiB. Many objects read in one call (fsck, pack walk) multiply this. The header describes per-object bounds only.
- Lines: cas-codec.h:147-153, cas-codec.c:221.
- Scenario: reasoned, not run. A pack of N compressed objects each declaring 100 MiB may force N sequential allocations; each is freed before the next (cas-codec.c:236 hands ownership to the caller, who frees it). Peak memory stays at one object, so the risk is CPU time.
- Falsifier: a pack with 100 objects declared at 100 MiB, timed against one object. Not run.
- Fix shape: optional, a per-call budget in the caller. Not required by this surface.

## What holds

- Output is capped at outlen for DEFLATE. third_party/miniz.c:2968 returns FAILED on any status other than DONE, so a stream longer than the declared length cannot write past the buffer. Probe P4 (random 64 KiB, which passes the ratio check) gave rc=0 for exact length, rc=-1 for declared 64 KiB-1, and rc=-1 for declared 64 KiB+1. The exact-equality contract at cas-codec-miniz.c:29 holds in both directions.
- Plaintext ceiling is checked before malloc: cas-codec.c:217 precedes cas-codec.c:221.
- The NONE length check is exact in both the wrapper (cas-codec.c:133) and the framed path (cas-codec.c:199).
- Unsupported codecs without MINIZ: the 'Z' tag returns CAS_ETYPE through cas_codec_decode (cas-codec.c:141), cas-codec.c:105-124 report it as unsupported, and the encoder guards at cas.c:1342-1344 and cas-pack.c:892 prevent emitting it. fsck maps ETYPE to NOCODEC (cas.c:1547-1549, cas-pack.c:529 path).
- MINIZ_NO_STDIO (Makefile:37) is applied to every object in a MINIZ build, and cas-codec-miniz.c does not use stdio.
- Allocation failure is handled: cas.c:1550 and cas-pack.c (fsck path) map CAS_ENOMEM to IOERR. Read path returns rc directly (cas.c:900-903).
- Encoder buffer sizing: cas.c:1344-1349 and cas-pack.c:893-896 pass the true capacity to the encoder, and cas-codec-miniz.c:40-44 reports a too-small output as CAS_ERR rather than writing past it.
- The existing unit tests (test_cas_codec.c) cover NONE mismatch, absent tags and the DEFLATE short-length case. Their suite was not run in this review.

Gaps: did not run the full `make MINIZ=1` test suite or any fuzzer. Did not audit miniz internals beyond the mem-to-mem wrapper and its return-code logic. Did not check the cas.c read path for a rehash after decode (outside this surface). Did not evaluate CAS_CODEC_USER beyond the wrapper contract. Probes compiled cas-codec.c, cas-codec-miniz.c and third_party/miniz.c directly with `gcc -O1`, not through the Makefile. Probe sources are in /tmp/harden-codec.

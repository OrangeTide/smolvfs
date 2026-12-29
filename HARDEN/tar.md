# HARDEN round: cas-tar (streaming tar reader) surface

Surface: `cas-tar`, a streaming ustar/pax/GNU tar reader over a
caller-supplied read callback. This is the primary untrusted-input parser
of the 0.7.0 arc: every byte it touches comes from an archive the library
does not control.
Commit: 3a25e67 (module added since the 0.6.0 round at 6a6df6b).
Files: cas-tar.c, cas-tar.h.
Nothing in the repo was edited during the review.

No standalone harness was built for this surface; the findings are reasoned
from the lines, and the end-to-end untrusted path is exercised by
`HARDEN/harness/oci_escape.sh` (oci.md), which drives the real cas-tar
reader over an in-memory stream. The extended-header cap (finding 1) names
the exact runnable test and the ASAN_OPTIONS that would run it.

## Observed

- Input buffering. `fill`/`rd_some`/`rd_exact`/`rd_upto` read through a
  fixed 64 KiB `inbuf` (cas-tar.c:9, 37-106). `rd_exact` returns -1 on a
  short read, so a truncated archive is an error, not a silent stop.
- Header. `cas_tar_next` reads 512-byte blocks (cas-tar.c:358-368), treats
  two all-zero blocks as the end (cas-tar.c:370-383), and verifies the
  stored checksum against an unsigned sum of the 512 bytes with the 8
  checksum bytes counted as spaces (cas-tar.c:386-393).
- Octal/base-256 fields. `parse_octal` (cas-tar.c:138-172) handles the GNU
  base-256 form (high bit of byte 0) with an overflow guard
  `v > (UINT64_MAX >> 8)` (cas-tar.c:150-151) and the octal form with
  `v > (UINT64_MAX - 7) / 8` (cas-tar.c:166-167); a non-octal digit is
  rejected.
- Name/prefix. The 100-byte name and, for ustar, the 155-byte prefix are
  duplicated and joined with a '/' (cas-tar.c:407-430). `dup_field` stops
  at the first NUL within the field (cas-tar.c:174-189).
- Extended headers. `read_block` (cas-tar.c:273-296) reads a whole pax or
  GNU long-name block: it refuses `size > cap` before `malloc(size+1)`
  (cas-tar.c:276-279), where the caps are TAR_PAX_MAX = 16 MiB and
  TAR_LONGNAME_MAX = 1 MiB (cas-tar.c:10-11, applied at cas-tar.c:440, 458).
- Pax records. `pax_apply` (cas-tar.c:205-269) parses `<len> <key>=<val>\n`
  records: the decimal length accumulates with a 10-digit cap
  (cas-tar.c:214-219) and the bound `off + rlen > len` (cas-tar.c:220-222);
  a NUL inside a value is rejected (cas-tar.c:239-240); it tracks `path`,
  `linkpath`, `size`, counts `SCHILY.xattr.*`, and refuses `GNU.sparse*`
  (cas-tar.c:241-265).
- Member data. `cas_tar_data` serves at most `remaining` bytes and skips
  the block padding at the end (cas-tar.c:514-536); `skip`/`skip_rest`
  consume unread data and padding through `rd_exact`, so an over-declared
  size reads to EOF and errors rather than looping (cas-tar.c:108-132).

## Judged

### 1. An extended-header block of attacker-declared size is capped before allocation

- Claim: without the cap, a pax 'x'/'g' or GNU 'L'/'K' header declaring a
  vast block size would drive `malloc(size+1)`; `read_block` refuses
  `size > cap` first, with cap = 16 MiB (pax) or 1 MiB (long name).
- Lines: cas-tar.c:273-296 (276-279); cas-tar.c:10-11; cas-tar.c:440, 458.
- Scenario: a hostile archive sets a pax header's size field to 256 MiB.
- Falsifier: reasoned, not run. Build a reader over a crafted 'x' header
  whose size field is 256 MiB (> 16 MiB cap) and call `cas_tar_next` under
  `ASAN_OPTIONS=max_allocation_size_mb=64:allocator_may_return_null=0`:
  with the cap, `cas_tar_next` returns -1 and nothing is allocated; with
  the `size > cap` line removed, read_block's `malloc` exceeds the 64 MiB
  ASan ceiling and aborts. (An uncapped-but-unallocatable size is not
  discriminating, since both paths then fail at the allocation; the ASan
  ceiling is what separates them.)
- Fix shape: present.

### 2. The pax record-length parse cannot run past the block

- Claim: a crafted pax record length could index outside the block if it
  overflowed `size_t` or exceeded the block; the length is bounded to 10
  digits and checked with `off + rlen > len` before the record is read.
- Lines: cas-tar.c:210-222.
- Scenario: a pax header whose first record claims a length far larger than
  the block, or a run of digits meant to wrap the accumulator.
- Falsifier: reasoned, not run. A pax block whose record length is 11 digits
  or exceeds the remaining block makes `pax_apply` return -1 (and
  `cas_tar_next` -1); no read past `data + len`. Confirmable under ASan with
  a crafted block.
- Fix shape: present.

### 3. A pax global SCHILY.xattr record is counted against the next entry

- Claim: the `klen >= 13 && SCHILY.xattr.` branch is not gated on
  `!global`, so a SCHILY.xattr record in a 'g' (global) header increments
  the pending `pxattrs`, which is then reported as the next real entry's
  `cas_tar_ent.xattrs` though that entry carries no xattr. Stats/flag only;
  no memory effect.
- Lines: cas-tar.c:261-262 (vs. the `!global` gate at 241, 246, 251).
- Scenario: an archive puts an xattr record in a global header.
- Falsifier: a 'g' header carrying `SCHILY.xattr.user.x=1` followed by a
  plain regular-file member yields `e->xattrs != 0` for that member.
  Reasoned from the lines.
- Fix shape: gate the SCHILY.xattr count on `!global`, matching path /
  linkpath / size; or document that xattr presence is archive-wide. Minor.

### 4. Typeflag 's' is accepted as a socket

- Claim: `type_of` maps typeflag 's' to CAS_TAR_SOCK, but ustar/pax/GNU
  define no 's' typeflag; a nonstandard archive is read where a stricter
  reader would reject the member.
- Lines: cas-tar.c:337.
- Scenario: an archive carries a member with typeflag 's'.
- Falsifier: a member with typeflag 's' yields type CAS_TAR_SOCK from
  `cas_tar_next` rather than an error. Reasoned from the lines.
- Fix shape: drop the 's' case (sockets are not archived) or leave it as a
  deliberate extension. Harmless either way; cas-oci stores a socket as an
  empty blob.

## What holds

- Every length that drives an allocation or an index is bounded before use:
  the extended-header caps (finding 1), the pax record-length guard
  (finding 2), the octal/base-256 overflow guards (cas-tar.c:150-151,
  166-167), and the 100/155-byte header fields copied by `dup_field`.
- A truncated or over-declared member is an error, not a hang:
  `rd_exact` fails at EOF and `skip` consumes only real bytes.
- GNU sparse members are refused (cas-tar.c:263-264) rather than parsed.

# HARDEN: fetch, privacy, supply, docs

Surface: FETCH + PRIVACY + SUPPLY + DOCS
Commit: 6a6df6b
Files: examples/cas-fetch.c, cas-omap.c and cas-omap.h (not on the fetch path), scripts/get-smolvfs.sh, .github/workflows/ci.yml, .github/workflows/release.yml, .gitignore, DOWNLOAD.md, README.md, the absence of SECURITY.md.

Nothing in the repo was edited.

Method: reads of the files above, `git grep` and `git log` checks, one probe of the vendoring script run from a throwaway archive under the session scratchpad. Items marked "reasoned, not run" were not reproduced.

## Observed

- O-1. examples/cas-fetch.c:50-73 `write_cb` grows a heap buffer by doubling with no upper bound. Lines 81-104 `http_get` set no size limit.
- O-2. examples/cas-fetch.c:86-93 set URL, write callback, FOLLOWLOCATION=1, FAILONERROR=1 and USERAGENT. No CURLOPT_TIMEOUT, LOW_SPEED_LIMIT/TIME, MAXFILESIZE, PROTOCOLS or REDIR_PROTOCOLS. `grep -n "TIMEOUT\|LOW_SPEED\|PROTOCOLS\|MAXFILESIZE\|https" examples/cas-fetch.c` matches only the usage comment on line 16.
- O-3. examples/cas-fetch.c:91 User-Agent is the constant `cas-fetch/1`. URLs are built only from `base`, `ref` and hex hashes (lines 284, 311). The local depot path is passed only to `cas_new` (line 269) and appears only in stderr messages.
- O-4. examples/cas-fetch.c:284-297 takes the first 64 hex digits of the `.root` response after leading whitespace. Trailing bytes are ignored. The root is then verified only as an object by address (store_object). Nothing authenticates the ref-to-root mapping. The ref is committed at line 353 with `cas_tree_ref_commit`.
- O-5. examples/cas-fetch.c:302-318 pops child hashes from the queue and builds `"%s/%.2s/%s"` URLs and local paths from them. The queue (lines 205-221) does no validation. The children come from `cas_tree_load` (line 336).
- O-6. cas-tree.c parse_entry (about lines 730-765 in the text-tree parser): after the `%o %d %d %lld %d` scan, the 64 bytes after the separator are copied into `e->hash` with `memcpy` (about line 750). There is no hex check. `tree_text_load` (about lines 830-870) calls it and adds the entry. The htree path (cas-tree.c:287, 414) hex-encodes from binary, so its hashes are always hex.
- O-7. cas.c:1385-1388 `cas_exists` returns 0 for an invalid hash. cas.c:1504-1506 `cas_fsck_object` returns `CAS_FSCK_BADNAME` for one. So the downstream store functions reject bad names, but cas-fetch's own URL and path code runs first.
- O-8. examples/cas-fetch.c:132-193 `store_object`: builds `dir` from the first two characters of the hash and `path` as `dir/hash`, then creates `dir/.fetch.XXXXXX`, writes the body, `rename`s it to `path`, runs `cas_fsck_object`, and on any non-OK status calls `unlink(path)` (line 185).
- O-9. examples/cas-fetch.c:179-180 handles REENCODED (htree) by calling `cas_tree_verify`. NOCODEC and any other failure are removed (line 185). Children are queued only after `store_object` succeeds (lines 318-341). Refs are committed only after the walk completes (line 353).
- O-10. scripts/get-smolvfs.sh:109-120: the SHA-256 check runs only when `SMOLVFS_SHA256` is set. Lines 9-10 say "The only version you ever vendor is one that was tagged". Default source is `<repo>/archive/refs/tags/<tag>.tar.gz` (line 79), and `SMOLVFS_ARCHIVE` may be any path or URL (lines 74-75).
- O-11. scripts/get-smolvfs.sh:86-101 uses `curl -fsSL` or `wget -qO`. No pin, no signature check, no TLS option. Provenance is written to UPSTREAM (lines 153-159) with the sha256 of whatever was fetched.
- O-12. .github/workflows/release.yml:10-11 `permissions: contents: write` at workflow level. Line 17 `actions/checkout@v4` with no `persist-credentials: false`. Lines 19-28 compare `$(make -s version)` with the tag via `GITHUB_REF_NAME` (an env var, double-quoted). Lines 35-42 run `gh release create "$GITHUB_REF_NAME" ... --verify-tag` with `GH_TOKEN: ${{ github.token }}` set only on that step. Lines 30-33 run `make test` before it.
- O-13. .github/workflows/ci.yml: trigger `pull_request` (line 5). No `permissions:` block anywhere in ci.yml. Actions are pinned by tag: `actions/checkout@v4` (lines 26, 37, 74, 87) and `coverallsapp/github-action@v2` (line 66). `${{ }}` appears only at line 23 (`matrix.os`). No `github.event.*` interpolation in any `run:` block.
- O-14. CI prerequisites: the `test` job (ci.yml:40) installs `lcov libcurl4-openssl-dev` and runs `make cas-fetch` (line 51). The `analyze` job (ci.yml:77) installs `libcurl4-openssl-dev` and runs `make analyze`, which builds cas-fetch (Makefile:244). The `sanitize` job (ci.yml:89) runs `make sanitize`, which builds only the test binaries (Makefile:249-251). `build` (ci.yml:29) runs `make all`, which excludes cas-fetch (Makefile:90-93). Release runs `make test` only (release.yml:32-33). The `apt-get install` lines have no preceding `apt-get update`.
- O-15. .gitignore includes `cas-fetch` (line 20) and `depot/` (line 55). It has no pattern for key files. `git check-ignore -v probe.key` and `git check-ignore -v secret.pem` print nothing.
- O-16. `git log --all -p` contains 0 occurrences of `/home/jon`, and 0 of `jon/`. `git grep HEAD` shows no absolute home path. The only author address in all commits is the maintainer's public address, which also appears in the copyright headers of most source files.
- O-17. SECURITY.md is absent at the root, in .github/ and in docs/. `.github/` holds only `workflows/`. `git grep -i "security\|vulnerab" HEAD -- '*.md'` returns no lines.
- O-18. DOWNLOAD.md:51-52 says object verification means "the transport and the origin's cache need not be trusted for integrity". DOWNLOAD.md:62-64 says "Ref authenticity is the trust anchor ... fetch refs over TLS from an origin you trust". DOWNLOAD.md:311-313 says "Fetch refs over TLS from a trusted origin, or sign them out of band". DOWNLOAD.md:315-318 describes signed version records as closing the hole.
- O-19. Probe (scratchpad, not the repo): `SMOLVFS_ARCHIVE=<local tar.gz> sh scripts/get-smolvfs.sh 0.0.1 <dest>` with no `SMOLVFS_SHA256` exited 0, installed the file, and wrote a UPSTREAM with the archive's sha256. The same run with `SMOLVFS_SHA256=0000` exited 1 with "sha256 mismatch".
- O-20. cas-omap.c: `cas_omap_load` (line 300) opens an object by hash and parses it. cas-omap is not referenced by cas-fetch or the CI build targets that were read. It is on the path only for consumers that load an omap from a depot. Not reviewed in depth.

## Judged

### H-001 BLOCK: cas-fetch trusts unvalidated tree-entry hashes, allowing a write and unlink outside the depot

- Claim: a hostile origin can make cas-fetch write an arbitrary-length body to a path outside the depot, overwriting an existing file there, then delete that path. The path comes from a tree entry hash field that is never checked for hex.
- Lines: cas-tree.c parse_entry (hash copy, about line 750, no hex check, see O-6); cas-fetch.c:296-338 (children queued unchecked); cas.c:1387-1388 (cas_exists returns 0 for bad names, so the fetch proceeds); cas-fetch.c:311-312 (URL from hash); cas-fetch.c:138-166 (dir and path from hash, `rename` at 166); cas-fetch.c:185 (`unlink(path)` on failure).
- Scenario (reasoned, not run): the origin serves a text tree (`%` header, lines `<mode> <uid> <gid> <mtime_s> <mtime_ns> <64-byte hash field> <name>`) whose one entry hash field is 64 bytes beginning with `..` and containing `/` path segments. The origin sets `refs/<ref>.root` to the SHA-256 of those bytes, which is a valid address. cas-fetch verifies the root, loads the tree, and queues the bogus child. `cas_exists` returns 0. The URL is fetched from the origin. `store_object` creates `<depot>/..` (exists), writes the body to `<depot>/../.fetch.XXXXXX`, and `rename`s it to `<depot>/../<rest of hash>`, replacing any existing file at that relative path. `cas_fsck_object` returns BADNAME, and `unlink` then removes the target. The ref is not committed, so the damage is the write and delete alone. The reachable targets are limited by the 64-byte field to about 60 characters of relative path from the depot's parent directory.
- Falsifier: take a copy of the tree into the scratchpad (not the repo), build `cas-fetch` there, put a sentinel file at a path the crafted hash reaches from `<depot>`, serve the crafted tree and root from a local HTTP server, and run `cas-fetch http://127.0.0.1:<port>/d main <depot>`. Discriminating: if the sentinel is replaced or removed, the finding stands. If the sentinel survives unchanged and no file is written outside the depot, the finding is wrong. Also check that the tree line parses: `tree_text_load` must accept it (the entry name must be non-empty, and entries must be in strictly ascending name order).
- Fix shape: validate every tree-entry hash with the same hex check used by `valid_hex_hash` in cas-tree.c, in `parse_entry` (library-wide, so vfs and castool benefit) and again in cas-fetch before queueing. In cas-fetch, reject any child that is not 64 lowercase or uppercase hex before building a URL or path. Use `O_EXCL`-style create or check the destination directory is inside the depot.

### H-002 HOLD: no response size cap, so a hostile origin can exhaust memory

- Claim: `write_cb` grows without limit, so a single object response can use all memory.
- Lines: cas-fetch.c:50-73; cas-fetch.c:81-104.
- Scenario (reasoned, not run): an origin returns 200 with an endless body (no Content-Length). The process reallocates by doubling until the OS kills it. The same applies to the `.root` response.
- Falsifier: serve an endless body from a local server and run `cas-fetch`. Discriminating: a passing build with a cap exits with an error at the cap. Current code: RSS grows without bound. Repo check: `grep -n "MAXFILESIZE\|size\|cap" examples/cas-fetch.c` shows only the buffer growth code.
- Fix shape: set `CURLOPT_MAXFILESIZE_LARGE` and also count bytes in `write_cb`, returning 0 past a per-object limit (for example 256 MiB). Make the root response limit small (for example 4 KiB).

### H-003 HOLD: no timeouts, so a slow or stalled origin can hang the client

- Claim: a server that trickles bytes or accepts a connection and stops responding blocks cas-fetch indefinitely.
- Lines: cas-fetch.c:86-93.
- Scenario (reasoned, not run): the origin sends one byte every 30 seconds. libcurl's default has no overall or low-speed limit, so the transfer does not fail.
- Falsifier: `grep -n "TIMEOUT\|LOW_SPEED" examples/cas-fetch.c` returns nothing (checked). Discriminating: with `CURLOPT_LOW_SPEED_LIMIT=1` and `CURLOPT_LOW_SPEED_TIME=30` set, the same trickle server causes an error within about 30 seconds. Without them, the process is still running after 120 seconds.
- Fix shape: `CURLOPT_CONNECTTIMEOUT`, `CURLOPT_LOW_SPEED_LIMIT`/`CURLOPT_LOW_SPEED_TIME`, and an overall `CURLOPT_TIMEOUT` sized for the largest object.

### H-004 WARN: scheme not enforced, and redirects may downgrade to plain HTTP

- Claim: cas-fetch accepts an `http://` base and follows redirects to any scheme that libcurl allows by default, so the request path can leave TLS. Object integrity still holds (see the "What holds" section), so the impact is confidentiality of the requested object hashes and the ref name.
- Lines: cas-fetch.c:89 (FOLLOWLOCATION=1, no REDIR_PROTOCOLS); cas-fetch.c:266-270 (no scheme check on `base`); DOWNLOAD.md:63 says to fetch refs over TLS.
- Scenario (reasoned, not run): base is `https://cdn.example/depot`. The CDN returns 302 to `http://cdn.example/...`. libcurl follows it in plaintext. A network observer sees the ref name and each object hash.
- Falsifier: `grep -n "PROTOCOLS\|https://" examples/cas-fetch.c` matches only the usage comment. Discriminating: after setting `CURLOPT_PROTOCOLS` and `CURLOPT_REDIR_PROTOCOLS` to `CURLPROTO_HTTPS` and rejecting an `http://` base, a 302 to `http://` fails and the plain-base run fails. Without the change, both succeed.
- Fix shape: reject a base that does not start with `https://`, unless the user passes an explicit flag for local testing. Restrict `CURLOPT_REDIR_PROTOCOLS` to HTTPS.

### H-005 HOLD: the ref-to-root mapping is unauthenticated

- Claim: cas-fetch records whatever root the origin names for `refs/<ref>.root` and prints "ref ... -> root" as if it were verified. DOWNLOAD.md says the ref is the trust anchor and must come from TLS or a signed record.
- Lines: cas-fetch.c:284-297 (no signature or TLS check on the ref), cas-fetch.c:353 (commit without authentication); DOWNLOAD.md:62-64 and 311-318.
- Scenario (reasoned, not run): a mirror or on-path attacker serves an older or different self-consistent snapshot as `main`. Every object verifies, so cas-fetch succeeds and records it.
- Falsifier: repo check: `grep -n "sign\|verify_ref\|signed" examples/cas-fetch.c` finds nothing. Discriminating: a fixed client that requires a signed version record for the ref refuses a valid tree served under an unsigned `.root`. The current client accepts it.
- Fix shape: either require a signed version record (the library's signed-record path, see cas-sign.h) with a pinned public key, or document cas-fetch as unauthenticated and print a warning on the ref line. The design doc already names the requirement, so the reference client should either meet it or say it does not.

### H-006 WARN: no integrity pin on the vendoring script, and the tag it fetches is mutable

- Claim: `scripts/get-smolvfs.sh` installs whatever archive the network returns when `SMOLVFS_SHA256` is unset. The comment that a vendored version is "one that was tagged" implies a pinned version, but a git tag can be moved and GitHub generates the source archive on demand.
- Lines: scripts/get-smolvfs.sh:9-10 (comment), 79 (tag URL), 109-120 (optional check), 153-159 (provenance records the hash after the fact).
- Scenario: a compromised repository or account replaces the tag, and every project that runs the script with no pin vendors the new archive.
- Falsifier: O-19 (probe run, exit 0 with no pin and no archive check). Discriminating: a fixed script that refuses to proceed with no `SMOLVFS_SHA256` exits nonzero on the same no-pin run. Current behavior: exit 0. The pinned run with a wrong hash correctly exits 1.
- Fix shape: make a pin mandatory unless `--unpinned` is given, publish a SHA-256 per release in the release notes or as an asset, and change the comment to say that a tag alone does not pin content.

### H-007 WARN: release job keeps write token in the checkout while building repo code

- Claim: the release job has `contents: write` for the whole workflow, and `actions/checkout@v4` persists the token in `.git/config` by default, so the `make test` steps that run repository code can use the write token.
- Lines: .github/workflows/release.yml:10-11 (workflow-level write), :17 (checkout with default credentials), :30-33 (build and test steps that run repo code).
- Scenario (reasoned, not run): code in the tagged tree (`make test` runs it) reads the persisted token from `.git/config` and writes to the repository. Exposure is limited to whoever can push a `v*` tag, who already has write access, so severity is limited.
- Falsifier: `grep -n "persist-credentials" .github/workflows/release.yml` returns nothing (checked, matches O-12). Discriminating: adding `persist-credentials: false` to the checkout step and moving `contents: write` to only the `gh release create` job makes the grep pass and the test job see no write token.
- Fix shape: `permissions: contents: read` at workflow level, `persist-credentials: false` on checkout, and a separate `publish` job that needs `contents: write` and runs only `gh release create`.

### H-008 WARN: ci.yml has no least-privilege permissions block

- Claim: ci.yml runs on `pull_request` and has no `permissions:` key, so each job gets the repository default token scope, which may be read-write.
- Lines: .github/workflows/ci.yml:5 (pull_request), no permissions key anywhere in the file.
- Scenario (reasoned, not run): a pull request branch changes a test or the Makefile, and `make test` runs with the default token. The coverage upload step (line 66) also runs with that token.
- Falsifier: `grep -n "permissions" .github/workflows/ci.yml` returns nothing (checked). Discriminating: adding `permissions: contents: read` at the top makes the grep match, and the coverage upload still succeeds on the main branch.
- Fix shape: `permissions: contents: read` at the top of ci.yml, and pin third-party actions to a commit SHA (`coverallsapp/github-action@v2` and the checkout action).

### H-009 WARN: SECURITY.md is absent, so there is no private vulnerability reporting route

- Claim: the repository has no documented route for reporting a vulnerability privately, and no document says where reporter addresses go or that they are kept out of public artifacts.
- Lines: repo root (no SECURITY.md), .github/ (no SECURITY.md, only workflows/), docs/ absent. README.md and DOWNLOAD.md contain no "security" or "vulnerab" text (O-17).
- Scenario: a reporter who finds the fetch bug in H-001 has no documented address. They may open a public issue, which exposes the exploit.
- Falsifier: `test -f SECURITY.md || test -f .github/SECURITY.md || test -f docs/SECURITY.md` exits nonzero, and `git grep -il "vulnerab\|security" HEAD -- '*.md'` returns nothing (both checked). Discriminating: a SECURITY.md that names a private route (for example GitHub private vulnerability reporting, or a maintainer address) makes the first test pass.
- Fix shape: add `.github/SECURITY.md` with the private reporting route, a supported-versions line, and a statement on whether reporter addresses are published or kept out of public artifacts. The maintainer decides the address to publish, so this is a question for the user.

### H-010 WARN: cas-fetch prints the base URL in error lines, which can expose embedded credentials

- Claim: `http_get` prints the full URL on failure, so a base URL with `user:password@` puts the password in stderr and in any CI log that captures it.
- Lines: cas-fetch.c:99-100.
- Scenario (reasoned, not run): `cas-fetch https://user:TOKEN@host/depot main ./cache` against an unreachable host prints `GET https://user:TOKEN@host/...`.
- Falsifier: run `cas-fetch https://u:SECRET@127.0.0.1:1/x main /tmp/d` (in the scratchpad). Discriminating: the printed line contains `SECRET` (finding stands). A fixed version prints no userinfo.
- Fix shape: strip userinfo from the URL before printing, or refuse URLs with userinfo and say to use a header or `.netrc`.

### H-011 NOTE: the .gitignore has no pattern for secret key files

- Claim: ATOLL requires secret keys to stay local, and cas-sign.h stores the seed in a user-chosen file. `.gitignore` does not guard against a key file being committed under a common name.
- Lines: .gitignore (no `*.key`, `*.pem`, `*.secret`, `*.sk` pattern).
- Falsifier: `git check-ignore -v probe.key secret.pem` prints nothing (checked). Discriminating: after adding `*.key` and `*.pem` to .gitignore, the same command prints a match for each.
- Fix shape: add key-file patterns, and note in the cas-sign docs that the key path should be outside the repository.

### H-012 NOTE: maintainer address is public in commit metadata and copyright headers

- Claim: every commit and most source headers carry the maintainer's address. This is a deliberate choice in the repo, but it is a privacy data point for any publish decision.
- Lines: `git log --all --format=%ae` returns one address; copyright headers in cas.c, cas-tree.c and others name it.
- Falsifier: `git log --all --format=%ae | sort -u` returns one address (checked). Discriminating: a repo whose commits use a noreply address returns none. Local paths and usernames: `git log --all -p | grep -c /home/jon` is 0 (checked), so the history has no home-path leak.
- Fix shape: user decision. Do not change copyright headers (the user's instructions forbid it).

### H-013 NOTE: CI prerequisites are present for each job that builds cas-fetch, with one reliability gap

- Claim: the libcurl and lcov prerequisites are covered wherever cas-fetch or coverage is built. The `apt-get install` lines run without `apt-get update`, so they can fail on a stale runner index.
- Lines: ci.yml:40 (lcov, libcurl), :51 (make cas-fetch), :77 (libcurl for analyze), :89 (sanitize builds test binaries only); Makefile:90-93 (`all` excludes cas-fetch); release.yml:30-33 (make test, no cas-fetch).
- Falsifier: `grep -n "apt-get" .github/workflows/ci.yml` shows no `update`. `make -n cas-fetch` in a clean checkout would fail on a missing curl header only on a runner without libcurl (reasoned). Discriminating: a passing CI run with `apt-get update` before install shows the install is not stale-index dependent.
- Fix shape: add `sudo apt-get update` before each install, or use `ubuntu-latest` with the prerequisites declared in one step reused by all jobs that need them.

### H-014 OPP: release is triggered by any `v*` tag without a branch check

- Claim: a tag pushed from a non-main commit creates a release with write permission. `--verify-tag` checks only that the tag exists on the remote.
- Lines: release.yml:5-8 (trigger), :43-46 (`--verify-tag`).
- Falsifier: `grep -n "merge-base\|is-ancestor\|main" .github/workflows/release.yml` returns nothing (checked). Discriminating: a release job that fails for a tag not reachable from main makes the grep match and rejects a tag on a side branch.
- Fix shape: add a step that checks `git merge-base --is-ancestor "$GITHUB_SHA" origin/main`, and protect `v*` tags with a repository ruleset.

## What holds

- W-1. Fetched objects are verified before trust (store_object, cas-fetch.c:132-193). For the valid-hash case, the bytes are checked with `cas_fsck_object` before any read, and htree is checked with `cas_tree_verify` (cas-fetch.c:179-180). A failed object is removed (line 185). Falsifier: serve a body that does not hash to its URL address. Discriminating: the file must not remain at `<depot>/<xx>/<hash>` after the run. Reasoned from code, not run.
- W-2. Children are enqueued only after their parent passed verification (cas-fetch.c:318-341), and the ref is committed only after the full walk (line 353). A failure at any point leaves no ref.
- W-3. The fetch never writes a file it already holds: `cas_exists` short-circuits (cas-fetch.c:308). Falsifier: rerun with a fully cached depot and see zero GET requests.
- W-4. Root address is hex-checked as 64 hex digits (cas-fetch.c:236-241), and URLs use only `base`, `ref` and hashes, with no local path or username (O-3). Falsifier: `grep -n "depot" examples/cas-fetch.c` shows the depot used only for local storage.
- W-5. User-Agent is the constant `cas-fetch/1` (cas-fetch.c:91). No hostname, username or path is sent in a header. Falsifier: `grep -rn "USERAGENT\|HTTPHEADER\|USERPWD" examples/` shows only the constant.
- W-6. Tag name is passed to shell through an environment variable and quoted (release.yml:22-24, 39-42). No `${{ }}` expression is interpolated into a `run:` block (grep in O-13). Falsifier: `grep -n '\${{' .github/workflows/*.yml` returns only `runs-on` and `GH_TOKEN`. A tag named with `$(...)` does not run code.
- W-7. ci.yml does not interpolate `github.event` fields into shell, so fork pull request titles and branch names cannot inject into a run step. Falsifier: `grep -n "github.event" .github/workflows/ci.yml` returns nothing.
- W-8. The vendoring script's pin check works when set: with `SMOLVFS_SHA256=0000` the run exited 1 before installing (O-19).
- W-9. Build prerequisites match their jobs: cas-fetch is built only in jobs that install libcurl (ci.yml:40-51, :77-82 for analyze), and release does not build it.
- W-10. No history privacy leak: `git log --all -p | grep -c /home/jon` is 0, and no home path appears in HEAD (O-16). Falsifier: the command above.

## Gaps

- cas-omap.c was not reviewed beyond confirming `cas_omap_load` parses a store object (O-20). It is not on the cas-fetch path. The `cas_omap_load` bounds checks were not read.
- cas_tree_verify (called for htree) was not read. The htree path was judged only by its hex-encoding at cas-tree.c:287 and 414.
- The TLS and redirect findings (H-004) are reasoned from libcurl defaults and were not probed against a server.
- H-001 was reasoned from code. It has not been built or run, and the falsifier needs a local HTTP server and a crafted tree.
- No timing or memory test for H-002 or H-003.
- GitHub's generated source archive stability, and whether `main` branch protection or tag rulesets exist, are not visible from the repo.
- SECURITY.md absence was checked in the working tree and history, not on the GitHub private vulnerability reporting settings page.

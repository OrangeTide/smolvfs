# Security policy

## Reporting a vulnerability

Report a suspected vulnerability privately. On GitHub, open a private report
through the repository's Security tab, under "Report a vulnerability" (GitHub
private vulnerability reporting). This keeps the details out of public issues
and pull requests until a fix is ready.

Please include enough to reproduce the problem: the affected version or
commit, the build options (for example `MINIZ=1` or `MONOCYPHER=1`), and the
smallest input or steps that trigger it. A failing test or a short harness in
the style of `HARDEN/harness/` helps most.

Do not include personal contact details in the report. A reply through the
private advisory thread reaches you without them, and anything written there
may later appear in a published advisory.

## Scope

smolvfs is a content-addressed store and a small VFS over it. The trust
boundary is documented in `ATOLL.md`: content from outside is validated as it
enters the store and trusted on read. The ongoing security review, its
findings, and the runnable falsifiers that check them live in `HARDEN.md`,
`HARDEN/`, and `HARDEN-REPORT.md`. A report that a stated invariant does not
hold, or that the trust boundary can be crossed, is in scope.

The example downloader under `examples/` is a worked example, not part of the
library. Issues in it are still welcome, noted as such.

## Handling

A confirmed report is fixed on a branch with a regression test and, where it
reproduces a memory-safety or trust-boundary fault, a falsifier under
`HARDEN/harness/`. The finding is recorded in `HARDEN.md` and the fix names it.

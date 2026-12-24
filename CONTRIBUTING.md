# Contributing to QimingOS

Thanks for wanting to help! QimingOS is meant to be a community project in the
Linux style: contributors keep their copyright, sign off their work with the
Developer Certificate of Origin (DCO), and maintainers review and merge.

## Ground rules

1. **License.** Everything you contribute is licensed under GPL-2.0-only unless
   the file says otherwise (documentation: CC-BY-4.0). Do not copy code whose
   license is incompatible with GPL-2.0.
2. **DCO, not a CLA.** Add `Signed-off-by: Your Name <you@example.com>` to every
   commit (`git commit -s`). This certifies the text in [DCO](DCO). We do **not**
   ask for copyright assignment, so your code stays yours and can be reused by
   any distribution.
3. **Be decent.** Read [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).

## Workflow

1. Fork the repository and create a topic branch from `main`.
2. Make small, logically separate commits with clear subjects
   (`subsystem: summary`, e.g. `mm: fix page-table leak on fork`).
3. Build and run the tests on Linux: `make && make test`. QEMU must pass.
4. Open a pull request (or send a `git format-patch` series to the mailing
   list once it exists). Describe the problem, the approach, and how you tested.
5. A maintainer reviews; at least one approval is required to merge, two for
   changes to public interfaces (boot protocol, syscall ABI, UAPI headers,
   license, governance).

Never force-push over a reviewed branch while review is in progress. Rebase
and re-sign (`git rebase --signoff`) when asked.

## What needs a design discussion first

Open an RFC issue (template: problem, proposal, alternatives, compatibility
impact, migration) **before coding** if your change touches:

- the boot protocol (`docs/boot-protocol.md`),
- the syscall ABI or `include/uapi/` headers (`docs/syscall-abi.md`),
- on-disk formats,
- the build model or kernel configuration interface,
- anything under GPL-2.0 license/governance.

Kernel-internal APIs are *not* stable and can change without an RFC; user-visible
ABIs are stable and change only by adding new interfaces.

## Coding style

- C11, freestanding, **no** SSE/MMX/FP in the kernel (build flags enforce it).
- 4 spaces, no tabs; 80-column soft limit; `/* ... */` comments.
- Functions `snake_case`, types `snake_case_t`, macros and constants
  `UPPER_SNAKE_CASE`.
- Check every allocation and user pointer; panic only for impossible internal
  states, return an error for anything reachable from user space.
- One logical change per patch; do not mix formatting with behaviour changes.

## Tests

`make test` boots `build/qiming.img` in QEMU headless and runs the scripted
self-test suite in `scripts/test.py`. New features should come with a test in
`kernel/selftest.c` or `scripts/test.py`. CI runs the same command on every
pull request, so a green local run is required. If you cannot run QEMU
locally, say so in the PR so a maintainer can run it for you.

## Reporting bugs

Use the issue template when available. Include: what you ran (`make`, QEMU
command), expected vs actual behaviour, serial log, and QEMU version
(`qemu-system-x86_64 --version`).

## Making a distribution

You do not need permission to redistribute QimingOS or a modified version:
GPL-2.0 grants that right. Follow the release and distribution rules in
[docs/open-source-model.md](docs/open-source-model.md): keep the license and
copyright notices, provide the complete corresponding source (including your
changes), and do not use the name "QimingOS" for a modified fork without
saying it is a fork. You do not have to send changes upstream, but we welcome
them.

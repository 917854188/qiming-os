# QimingOS Governance

This is a short, community-oriented governance model inspired by the Linux
kernel. It is intentionally lightweight while the project is young.

## Roles

- **Contributors** — anyone who sends patches, reviews, documentation, tests,
  bug reports, or distribution recipes. No formal membership is needed.
- **Maintainers** — listed in [MAINTAINERS](MAINTAINERS), one per subsystem.
  Maintainers review and merge changes in their area, keep their subsystem
  buildable and tested, and mentor new contributors.
- **Release manager** — one maintainer (currently rotating) responsible for
  tags, release notes, signed checksum files, and release images.

## Decision making

- Day-to-day changes: lazy consensus — a maintainer may merge after review if
  nobody objects. At least one approval is needed; two for public interfaces
  (boot protocol, syscall ABI, UAPI, disk formats, license, governance).
- Cross-subsystem or controversial changes: an RFC issue followed by a public
  comment period of at least 7 days. The affected maintainers decide together
  and record the outcome in the issue and, if it changes a contract, in `docs/`.
- If maintainers cannot agree, the decision goes to a public vote of the
  maintainers (simple majority, at least 5 votes; while fewer than 5 maintainers
  exist, the release manager decides after a 7-day comment period and must
  explain the reasoning).
- License or governance changes require a supermajority (2/3) of maintainers
  and a 14-day public notice.

## Becoming a maintainer

Consistent, high-quality contributions over time plus willingness to review
other people's patches. Any existing maintainer nominates; after a 7-day
comment period without blocking objections the nominee is added to MAINTAINERS.
Maintainers who are inactive for 6 months may be moved to emeritus status by
notice on the mailing list.

## Releases

- Version numbers: `MAJOR.MINOR.PATCH` following semver. Before 1.0, minor
  releases may change internal APIs; user-visible ABIs follow the stability
  promise in `docs/syscall-abi.md` and `docs/boot-protocol.md` from v0.1 on.
- Release cadence: a minor release roughly every 2–3 months, tagged `vX.Y.Z`
  on `main`. Every third minor release on a branch may be an **LTS** release
  with fixes backported for 12 months.
- A release is: git tag + source tarball + `SHA256SUMS` + optional signed
  checksum + prebuilt images + `CHANGELOG.md` entry + updated docs.
- Distributions are independent: they may base themselves on any tag or
  commit, patch it, rename and redistribute per GPL-2.0. Upstream does not
  control their release process.

## Forks and distributions

Forks are explicitly allowed and encouraged. You may use the QimingOS name only
for unmodified upstream releases; a modified version should carry its own name
(e.g. "FooOS, based on QimingOS") while preserving GPL copyright notices and
source-availability obligations.

## Code of conduct

See [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md). Reports go to the maintainers
privately; enforcement is decided by maintainers not involved in the report.

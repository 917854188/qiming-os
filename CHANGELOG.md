# Changelog

All notable user-visible changes are recorded here. The format follows
[Keep a Changelog](https://keepachangelog.com/) and versions follow
[Semantic Versioning](https://semver.org/) on the terms in
`docs/open-source-model.md`.

## [Unreleased]

### Added

- Boot chain: stage1 (INT 13h LBA loader), stage2 (A20, E820, page tables,
  long-mode switch, kernel copy), boot protocol v1 (`QMKB` header, `boot_info`
  at physical `0x8000`).
- Kernel: serial + VGA console, `kprintf`, GDT, IDT/exceptions, 8259 PIC, PIT
  timer, PS/2 keyboard input, E820-derived physical memory allocator, paging
  helpers, kernel heap, preemptive round-robin kernel-thread scheduler, serial
  command shell, in-kernel self-tests.
- Tooling: `tools/mkimage.py` disk image builder, `scripts/test.py` headless
  QEMU test suite, `scripts/screenshot.sh` headless VGA capture,
  `scripts/ppm2png.py`, `tools/setup-server.sh`, `tools/add-spdx.sh`.
- Open-source governance files: `LICENSE` (GPL-2.0), `CONTRIBUTING.md`, `DCO`,
  `GOVERNANCE.md`, `MAINTAINERS`, `CODE_OF_CONDUCT.md`, issue/PR templates, CI.
- Documentation: architecture, boot protocol, syscall ABI draft, package format
  draft, open-source/distribution model, roadmap, testing guide.

### Fixed

- stage1 jumped to `0xA000:0` (linear `0xA0000`, VGA memory) instead of
  `0x0A00:0` (linear `0xA000`); stage2 never executed.
- stage2 wrote disk-address-packet fields at offsets +4/+6/+8/+12/+16 instead
  of +2/+4/+6/+8/+12 — reading the kernel with INT 13h AH=42h failed with
  `AH=01`. Verified on the build server: `make test` -> 27 passed, 0 failed.
- PMM did not reserve the kernel's `.bss` (not present in the flat image loaded
  from disk), so the first 2 MiB heap allocation zeroed the PMM bitmap and boot
  stack and the kernel hung in `kheap_init`. The PMM now reserves everything
  up to the linker's `_kernel_end`.
- Scheduler kept exited threads as `dead` rows; the slot is now reaped
  immediately and reused by the next `sched_create()`.
- Kernel banner and `about` command still said "MIT License" despite the
  repository adopting GPL-2.0-only; both now print `GPL-2.0-only`.
- stage2 serial boot diagnostics (`S2`, `!AH/DL`) are now behind
  `%define DEBUG_SERIAL` (off by default) so the serial console is clean.

### Notes

- No release yet. First release tag will be `v0.1.0` once the gates in
  `docs/open-source-model.md` are met.

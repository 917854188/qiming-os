# Open Source Model — Releases, Distributions, Forks

QimingOS is built to work like the Linux kernel ecosystem, not like a
single-vendor product: the kernel project publishes stable interfaces and
releases; independent people and companies build *distributions* on top.

## Three layers

```
  qiming-os (this repo)     kernel + boot chain + build tools + UAPI + docs
          │                 GPL-2.0-only, community governed
          ├── qiming-userland   libc, init, shell, core utilities (separate repo)
          └── qiming-distro-*   distribution recipes: config, package list,
                                init choice, branding, release schedule
```

The kernel repository never embeds a userland: it boots, sets up memory and
drivers, and loads `/sbin/init`. Anything else is replaceable by a
distribution. A distribution needs no permission from upstream and does not
have to contribute its patches back (GPL-2.0 only requires that recipients get
the corresponding source for the binaries they receive).

## What stays stable (the contracts)

- `docs/boot-protocol.md` — disk layout, `boot_info` v1, entry state. A
  distribution can replace stage1/stage2 with its own bootloader as long as it
  honours this.
- `docs/syscall-abi.md` — register convention, syscall numbers, `errno`,
  `include/uapi/` headers. Add-only after v0.1.
- On-disk filesystem formats and package format, each documented in `docs/`.

Everything else (kernel-internal C APIs, data structures, build internals) is
free to change between releases.

## Versioning and releases

- `MAJOR.MINOR.PATCH` (semver). Before 1.0 (`0.Y.Z`) internals may change in
  any release; user-visible ABIs still follow the contract rules.
- `vX.Y.Z` tags on `main`; `CHANGELOG.md` lists user-visible changes.
- Release artifacts: source tarball, prebuilt raw image / ISO, `SHA256SUMS`
  (signed by the release manager), docs snapshot. `tools/mkrelease.sh` /
  `make release` builds the set and can sign `SHA256SUMS` with
  `SIGN_KEY`; `docs/release.md` describes the artifacts and verification.
- LTS: every third minor release can be branched `linux-style` as
  `vX.Y-stable` with fixes backported for 12 months.
- Criteria for v0.1.0 (first public release): QEMU self-test green, user mode
  + minimal shell working, docs for boot protocol/syscall ABI/UAPI, license and
  governance files in tree, reproducible `make image` on a clean Debian/Ubuntu
  box.

## How to make a distribution

1. Pick a release tag (or any commit) and clone it.
2. Choose or write your userland and init; build a root filesystem image with
   your package format/repo.
3. Configure the kernel with your config (`make defconfig` / `menuconfig` once
   available) and build the kernel.
4. Combine kernel + rootfs into your image format using `tools/mkimage.py` or
   your own tools (honouring `boot-protocol.md`).
5. Publish under your own name, e.g. **"FengOS, a QimingOS distribution"**,
   with your source tarball, build scripts, and the GPL-2.0 license text.
   Modified kernels should not be called "QimingOS" alone; unmodified builds
   from a release tag may be called "QimingOS vX.Y.Z".

The repository keeps a `distro/` example (`distro/minimal/`, slice 3.2): a
one-command build (`bash distro/minimal/build.sh`) of the kernel, the
userland, a `welcome` `.qpk` package and a bootable ISO using its own
Kconfig-style config and initrd overlay; fork it by copying the directory and
editing `overlay/`, `pkg/` and `config` (`distro/minimal/README.md`).

## Package format (planned)

`.qpk` = ar/tar-like container with `meta.json` (name, version, depends,
size, sha256), the payload, optional pre/post-install scripts; a repository is
a signed index file `Packages` plus `.qpk` files over HTTP. The format is
documented in `docs/package-format.md` before v0.1; third-party tools may
reimplement it.

## Contributing and forking

- Contributions: DCO sign-off, no copyright assignment — see CONTRIBUTING.md.
- Governance: MAINTAINERS per subsystem, lazy consensus, RFC + 7 days for
  contracts, 2 approvals for public interfaces — see GOVERNANCE.md.
- Forks are welcome; keep notices and provide source as GPL-2.0 requires, use
  a distinct name for modified versions, and consider sending patches upstream.
- License/GPL compliance: full GPL-2.0 text is in `LICENSE`; every source file
  should carry an `SPDX-License-Identifier: GPL-2.0-only` tag (add them when
  touching a file, or in a dedicated sweep commit).

## Roadmap for the ecosystem

- **M2** userland + syscall ABI v1, `/sbin/init`, shell.
- **M3** VFS + ramfs/QFS, block driver, `qpm` package manager prototype.
- **M4** `make iso`, Kconfig, release tooling (`make release`,
  tag-driven workflow), `qiming-distro-minimal` example, loadable modules,
  PCI networking (e1000, e1000e, RTL8139 and virtio-net), an AHCI SATA block driver, an NVMe block driver, USB mass storage, an AF_INET socket layer (UDP, TCP client and server),
  DNS resolution, `wget`, multi-user permissions (uid/gid, file modes,
  setuid `su`), a USB UHCI host controller with HID keyboard and a Bluetooth
  host stack (HCI, L2CAP, SDP, RFCOMM) with a virtual HCI controller, an
  LZ4-compressed embedded initrd, ACPI power management (`poweroff`,
  `reboot`, `acpi`), a legacy virtio-blk block driver (`vblk0`), and a
  read-only FAT32 filesystem driver (all
  implemented; the first tag
  **v0.1.0** is pending).
- Later: GATT, real Bluetooth hardware, SMP, portability, LTS branches.

# Releases

QimingOS has no external runtime dependencies: a release is a set of
self-contained artifacts built from the two GPL-2.0-only repositories
(`qiming-os` and `qiming-userland`) plus documentation. This page describes the
release tooling (`tools/mkrelease.sh`), the artifact set, signing, and the
tag-driven GitHub Actions workflow.

## Building a release set

```sh
# from a qiming-os checkout with a sibling ../qiming-userland checkout
make release

# or explicitly, with a version and an output directory
bash tools/mkrelease.sh --version 0.1.0 --out dist
bash tools/mkrelease.sh --userland /path/to/qiming-userland --no-smoke
```

`tools/mkrelease.sh` (invoked by the `make release` target) does the
following:

1. Locates the `qiming-userland` checkout: `--userland PATH`, then
   `$QIMING_USERLAND`, then a `qiming-userland` sibling of the kernel tree
   (or `$USERLAND_DIR` when it contains a `Makefile`).
2. Builds the userland (`make -C $USERLAND`) and an out-of-tree kernel build
   in `$OUT/build` with the **default** configuration. `CONFIG_FILE` points at
   a path that does not exist, so a developer's `.config` cannot leak into a
   release.
3. Copies the bootable images and the kernel/initrd binaries with
   versioned names.
4. Creates reproducible source tarballs (`git archive` when the tree is a git
   checkout, otherwise a sorted tar with zero timestamps and numeric owners)
   and a tarball of the prebuilt userland ELFs.
5. Generates `release-notes-<version>.md` from the matching `CHANGELOG.md`
   section (`## [<version>]`, falling back to `## [Unreleased]`).
6. Boots the release ISO in QEMU (`-cdrom ... -boot d`, `QEMU_MEM`, default
   `2048M`) and waits for the ramfs mount line and the ring-3 shell prompt.
   Skip with `--no-smoke`.
7. Writes `SHA256SUMS` over every artifact (the smoke log is excluded).
8. When `SIGN_KEY` is set, signs `SHA256SUMS` into `SHA256SUMS.asc` with
   `gpg --detach-sign --armor`.

Options: `--out DIR` (default `build/release`), `--version VER` (default:
`git describe --tags --always --dirty`, else `0.1.0-dev`), `--userland PATH`,
`--no-build`, `--no-smoke`, `--help`.

## Artifact set

| File | Contents |
| --- | --- |
| `qiming-os-<ver>.iso` | Bootable El Torito CD image (`-cdrom img.iso -boot d`) |
| `qiming-os-<ver>.img` | Raw boot disk image (`-drive format=raw,file=img.img`) |
| `qiming-os-<ver>-data.img` | 512 KiB QFS1 data disk mounted at `/disk` |
| `qiming-os-<ver>-initrd.img` | QILZ-wrapped QIR1 ramfs archive (LZ4 block) embedded in the kernel |
| `qiming-os-<ver>-kernel.bin` | Flat kernel binary (loaded by the boot chain) |
| `qiming-os-<ver>.tar.gz` | Kernel source tarball |
| `qiming-userland-<ver>.tar.gz` | Userland source tarball |
| `qiming-userland-<ver>-bin.tar.gz` | Prebuilt userland ELFs (`build/*.elf`) |
| `release-notes-<ver>.md` | Release notes extracted from `CHANGELOG.md` |
| `SHA256SUMS` | SHA-256 checksums of the files above |
| `SHA256SUMS.asc` | Detached OpenPGP signature (only when `SIGN_KEY` is set) |

## Verifying a release

```sh
sha256sum -c SHA256SUMS
gpg --verify SHA256SUMS.asc SHA256SUMS   # when signed
```

Boot check without the release script:

```sh
qemu-system-x86_64 -cdrom qiming-os-0.1.0.iso -boot d \
  -drive format=raw,file=qiming-os-0.1.0-data.img,index=1,if=ide \
  -m 2048M -display none -serial stdio -monitor none -no-reboot
```

The README prints `ramfs mounted at / (38 files, ... bytes)` on the default
configuration; the `distro/minimal` recipe prints 32 files.

## Versioning

Versions follow Semantic Versioning on the terms in
[open-source-model.md](open-source-model.md). Until the first tag, `uname -r`
reports `0.1.0`, `uname -v` names the development slice, and CHANGELOG
entries collect under `## [Unreleased]`. The first tagged release is planned
as `v0.1.0`.

## Signing

`SIGN_KEY` selects a gpg key id or fingerprint; the release script runs
`gpg --batch --yes --local-user "$SIGN_KEY" --detach-sign --armor` over
`SHA256SUMS`. Without a maintainer key the checksums are unsigned and the
script states so explicitly. CI publishes unsigned artifacts unless a signing
key is configured as a repository secret (future work: pass a secret key to
the workflow and set `SIGN_KEY`).

## CI workflow

`.github/workflows/release.yml` runs on pushes of `v*` tags:

1. checks out `qiming-os` (full history for `git archive`) and
   `917854188/qiming-userland` into `qiming-userland`;
2. installs the toolchain (`build-essential`, `nasm`, `binutils`,
   `qemu-system-x86`, `python3`, `gnupg`);
3. runs `tools/mkrelease.sh --version "${GITHUB_REF_NAME#v}" --out dist`;
4. verifies `sha256sum -c SHA256SUMS`;
5. creates a GitHub Release with `gh release create` attaching the images,
   tarballs, notes and checksums.

### Cutting a release

```sh
# update CHANGELOG.md: rename ## [Unreleased] to ## [0.1.0] (optionally
# open a new empty ## [Unreleased] section), commit and push to main
git tag -a v0.1.0 -m "QimingOS 0.1.0"
git push origin v0.1.0
```

The `release` workflow then builds, smoke-tests, checksums and publishes the
release. The regular CI workflow still builds and tests `main` on every push.

## Current status

Release tooling, the tag-driven workflow and the docs on this page are
implemented (M4 slice 3.3), loadable kernel modules (slice 3.4:
`insmod`/`rmmod`/`lsmod` with an ELF64 loader and `/lib/modules/hello.ko`)
are in tree, and M5 slices 5.0/5.1/5.2/5.3/5.4/5.5/5.6/5.7/5.8/5.9/5.10/6.0/6.1/6.2/6.3/6.4/6.5 add PCI/e1000/e1000e
and RTL8139/virtio-net IPv4 networking, an AHCI SATA block driver (`ahci0`), an NVMe
block driver (`nvme0`), a USB
mass-storage driver (`usb0`), the AF_INET
socket layer (UDP, TCP client and TCP server
sockets), DNS/host-name resolution, `wget`, multi-user permissions
(uid/gid, file modes, `chmod`/`chown`, setuid `su`), a USB UHCI host
controller with hub/device enumeration and a HID boot keyboard (`lsusb`),
a Bluetooth host stack (HCI, L2CAP, SDP, RFCOMM) over a virtual HCI
controller with USB HCI transport hooks, an LZ4-compressed embedded
initrd (`QILZ`), ACPI power management (`acpi`, `poweroff` via the S5
sleep type, and `reboot` via the ACPI reset register), and a legacy
virtio-blk block driver (`vblk0`), and a read-only FAT32 filesystem driver
(`fatls`, `fatcat`). A real signed
`v0.1.0` release (tag,
changelog section, optional GPG key) has not been published yet.

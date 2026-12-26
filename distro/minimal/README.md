# QimingOS minimal distro recipe

An example "distro" for QimingOS: one command builds the kernel, the
`qiming-userland` programs, a demo `.qpk` package and a bootable El Torito
ISO, then smoke-boots the ISO in QEMU. It is also the template for a
third-party fork: copy this directory, change the overlay files and package
list, and keep the kernel and userland repositories untouched.

## Requirements

`gcc`, `ld`, `nasm`, `python3`, `make`, `sha256sum`, `git` and (for the
smoke test) `qemu-system-x86_64`. A `qiming-userland` checkout is used from
`$QIMING_USERLAND`, from a sibling `../qiming-userland` directory, or is
shallow-cloned automatically into `out/userland`.

## Usage

```sh
distro/minimal/build.sh                      # build + boot smoke test
distro/minimal/build.sh --no-smoke           # build only
distro/minimal/build.sh --userland /path/to/qiming-userland
QIMING_USERLAND=../qiming-userland distro/minimal/build.sh
```

Outputs are written to `distro/minimal/out/`:

| File | Description |
| --- | --- |
| `qiming-minimal.iso` | Bootable El Torito CD image (`-cdrom`, `-boot d`) |
| `qiming-minimal.img` | Raw disk image with the same layout |
| `qiming-minimal-data.img` | QFS1 data disk mounted at `/disk` |
| `manifest.txt` | Artifact list with sizes and source revisions |
| `SHA256SUMS` | Checksums of the artifacts and the manifest |
| `smoke.log` | Serial output of the QEMU boot smoke test (when it runs) |

Boot manually with:

```sh
qemu-system-x86_64 -cdrom out/qiming-minimal.iso -boot d \
    -drive format=raw,file=out/qiming-minimal-data.img,index=1,if=ide \
    -m 2048M -display none -serial stdio -monitor none -no-reboot
```

## What the recipe does

1. **Config** (`config`): a Kconfig-style `.config` with `USERLAND=y`,
   `DEV=y`, `QFS=y` and `DEMO_REPO=n`, `EMBEDDED_TESTS=n` — the distro ships
   the real userland programs instead of the `/repo` demo and the embedded
   self-test programs.
2. **Overlay** (`overlay/`): files merged into the initrd by
   `INITRD_OVERLAY` (`tools/mkinitrd.py` gains an optional overlay
   directory; files with the same path replace the defaults). Here:
   `/etc/motd` (distro welcome text) and `/etc/os-release`.
3. **Package** (`pkg/`, `tools/mkpkg.py`): builds `welcome-1.0.0-x86_64.qpk`
   (payload `usr/share/welcome.txt`) into `/repo` in the initrd, with an
   `index.json`; inside QEMU run `run /bin/qpm list`, `run /bin/qpm install
   welcome` and `run /bin/cat /usr/share/welcome.txt`.
4. **Build**: `make -C ../.. BUILD=out/build CONFIG_FILE=config
   USERLAND_DIR=... INITRD_OVERLAY=out/overlay image iso` — an out-of-tree
   build directory, so the normal kernel tree `build/` is untouched.
5. **Artifacts + smoke test**: copies the ISO/disk images, writes
   `manifest.txt` and `SHA256SUMS`, then boots the ISO and checks the ramfs
   mount line and the ring-3 shell prompt.

The base initrd (`/sbin/init`, `/bin/hello`, `/etc/motd`, the userland
programs and `/etc/os-release`, `/repo/index.json` and the welcome package)
ends up with 27 files (including `/etc/hosts` from the base initrd and the example module `/lib/modules/hello.ko`);
the boot log reports the count.

## Forking

Copy `distro/minimal/` to a new directory (for example `distro/myos/`) and
edit:

- `overlay/` — extra or replaced initrd files,
- `pkg/` — payload files, and the `mkpkg.py` command in `build.sh`
  (name, version, summary, source:dest pairs),
- `config` — feature flags (see `docs/kconfig.md`).

The build only needs the kernel tree and a userland checkout, so a fork can
be maintained outside this repository. The CI workflow runs this recipe on
every push to verify it keeps working.

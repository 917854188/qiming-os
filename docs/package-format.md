# QimingOS Package Format (`.qpk`) — draft

Status: **prototype implemented** (M3 slice 2.0): `tools/mkpkg.py` builds a
repository with uncompressed ustar `.qpk` files, and the `qpm` utility in
`qiming-userland` lists, installs and removes packages from a local directory
repository (the demo repository is packed into the initrd as `/repo`, demo
package `hello` 1.0.0). Gzip compression, HTTP repositories, signatures,
dependency resolution and install scripts are not implemented yet. The goal
is a format simple enough that every distribution and third-party tool can
implement it in an afternoon while still being safe and verifiable.

## Container

A `.qpk` file is a POSIX `ustar` tar archive (optionally gzip-compressed,
`.qpk.gz`, detected by magic bytes). Members:

```
meta.json            package metadata (required, first entry)
payload/...          installed files, paths relative to the root
scripts/pre-install  optional POSIX shell script, runs before files are installed
scripts/post-install optional POSIX shell script, runs after files are installed
```

No absolute paths, no `..`, no symlinks pointing outside the root, no setuid
bits are installed by default (a distribution policy may allow setuid through
`meta.json` flags).

## `meta.json` (version 1)

```json
{
  "format": 1,
  "name": "hello",
  "version": "1.2.3",
  "arch": "x86_64",
  "summary": "Example package",
  "depends": ["libc>=0.1.0"],
  "conflicts": [],
  "provides": ["hello"],
  "size": 12345,
  "payload_sha256": "…",
  "source": "https://example.org/hello-1.2.3.tar.gz",
  "license": "GPL-2.0-only"
}
```

- `name`: lowercase `[a-z0-9][a-z0-9+._-]*`, unique in a repository.
- `version`: semver; dependency operators `=`, `>=`, `<=`, `>`, `<` with no
  spaces (`libc>=0.1.0`).
- `size`: installed size in bytes (uncompressed payload).
- `payload_sha256`: SHA-256 of `payload/` concatenated in tar order (the
  repository index stores the SHA-256 of the complete `.qpk` file).

## Repository index

A repository is a directory over HTTP(S):

```
index.json        { "format": 1, "revision": "<monotonic string>",
                    "packages": [ {same keys as meta.json}, ... ] }
pool/<name>/<name>-<version>-<arch>.qpk
index.json.sig    optional detached signature over index.json
```

`qpm` (the package manager prototype) fetches `index.json`, resolves
dependencies, downloads packages from `pool/`, verifies the SHA-256 in the
index, and installs atomically. Distributions may host their own index; the
format is not tied to any upstream repository or URL.

### Prototype (`qpm`, M3 slice 2.0)

`qpm [-r REPO] list | info NAME | install NAME | remove NAME` (default
`REPO=/repo`). `index.json` entries in the prototype index carry the SHA-256
of the complete `.qpk` file as a `"sha256"` key. `install` reads the index,
reads `pool/<name>/<name>-<version>-<arch>.qpk`, checks the index `sha256`,
validates every ustar header checksum, checks that `meta.json` names the same
package and that its `payload_sha256` matches the concatenated payload data,
rejects unsafe member paths (absolute paths, `.` or `..` components), creates
directories under the ramfs root, writes the payload files, records
`<name> <version>` in `/var/lib/qpm/installed` and the installed files in
`/var/lib/qpm/<name>.files`. `remove` unlinks the recorded files and drops the
records. Only uncompressed ustar archives and local directory repositories are
supported; gzip, HTTP, signatures, dependency resolution and install scripts
are planned.

## Stability

The format version is `"format": 1`. Readers must reject unknown major
`format` values with a clear error and ignore unknown JSON keys. A breaking
change requires `format: 2` and a new document section; supporting both in
parallel is expected for at least one LTS cycle.

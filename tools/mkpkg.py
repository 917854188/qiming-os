#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build a tiny .qpk repository (index.json + pool/<name>/<name>-<ver>-<arch>.qpk).

The package format is documented in docs/package-format.md: a POSIX ustar
archive with meta.json first, then payload/... members. This tool is the
host-side helper used by the Makefile to embed a demo repository (package
"hello" with a program and a data file) into the initrd.

Usage: mkpkg.py OUT_REPO NAME VERSION ARCH SUMMARY SRC:DEST [SRC:DEST...]
"""
import hashlib
import io
import json
import os
import sys
import tarfile


def tar_member(name, data, mode=0o644):
    ti = tarfile.TarInfo(name)
    ti.size = len(data)
    ti.mode = mode
    ti.mtime = 0
    ti.uid = ti.gid = 0
    ti.uname = ti.gname = ""
    return ti, data


def main():
    if len(sys.argv) < 7:
        sys.exit("usage: mkpkg.py OUT_REPO NAME VERSION ARCH SUMMARY SRC:DEST ...")
    out_repo, name, version, arch, summary = sys.argv[1:6]
    payload = []
    for spec in sys.argv[6:]:
        src, _, dest = spec.partition(":")
        if not dest:
            sys.exit("mkpkg.py: expected SRC:DEST, got %r" % spec)
        with open(src, "rb") as f:
            data = f.read()
        payload.append((dest.replace("/", "/").lstrip("/"), data))

    payload_size = sum(len(d) for _, d in payload)
    payload_hash = hashlib.sha256()
    for _, d in payload:
        payload_hash.update(d)

    meta = {
        "format": 1,
        "name": name,
        "version": version,
        "arch": arch,
        "summary": summary,
        "depends": [],
        "conflicts": [],
        "provides": [name],
        "size": payload_size,
        "payload_sha256": payload_hash.hexdigest(),
        "source": "",
        "license": "GPL-2.0-only",
    }
    meta_bytes = (json.dumps(meta, indent=2) + "\n").encode("utf-8")

    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.USTAR_FORMAT) as tf:
        ti, data = tar_member("meta.json", meta_bytes)
        tf.addfile(ti, io.BytesIO(data))
        for dest, data in payload:
            ti, data = tar_member("payload/" + dest, data)
            tf.addfile(ti, io.BytesIO(data))
    qpk = buf.getvalue()

    pool_dir = os.path.join(out_repo, "pool", name)
    os.makedirs(pool_dir, exist_ok=True)
    qpk_name = "%s-%s-%s.qpk" % (name, version, arch)
    qpk_path = os.path.join(pool_dir, qpk_name)
    with open(qpk_path, "wb") as f:
        f.write(qpk)

    entry = dict(meta)
    entry["sha256"] = hashlib.sha256(qpk).hexdigest()
    index = {"format": 1, "revision": "1", "packages": [entry]}
    index_path = os.path.join(out_repo, "index.json")
    with open(index_path, "w") as f:
        json.dump(index, f, indent=2)
        f.write("\n")

    print("mkpkg:   %s %s (%s, %d bytes payload, %d bytes qpk, sha256 %s)"
          % (name, version, arch, payload_size, len(qpk), entry["sha256"]))


if __name__ == "__main__":
    main()

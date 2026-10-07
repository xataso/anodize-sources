#!/usr/bin/env python3
"""Exercises the in-place OBB patch against a fake OBB, because the real one is 1.6 GB.

`--apply` rewrites bytes inside an archive the game will refuse to re-download
cheaply, and the failure mode is silent: a wrong CRC offset or a stale central
directory looks like success until the phone says the OBB is corrupt. This builds a
stored zip shaped like a Unity OBB - filler entry, the real definitions bundle,
another filler after it so a broken offset would show - then patches, checks, and
restores it.

    python tools/test_obb_patch.py
"""
import hashlib
import os
import subprocess
import sys
import tempfile
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import remap_skin  # noqa: E402  (path has to be set first)

import UnityPy  # noqa: E402

BUNDLE = os.path.join(os.environ["LOCALAPPDATA"], "Temp", "so2",
                      "builtincollections_definitions.bundle")
ENTRY = "assets/bin/Data/6f/builtincollections_definitions.bundle"
PAIRS = os.path.join(HERE, "popular_pairs.txt")


def digest(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def build_obb(path, bundle):
    """A Unity OBB stores every entry, never deflates, which is what makes this work."""
    with zipfile.ZipFile(path, "w", zipfile.ZIP_STORED) as zf:
        zf.writestr("assets/bin/Data/globalgamemanagers", os.urandom(4096))
        zf.writestr(ENTRY, bundle)
        zf.writestr("assets/bin/Data/level0", os.urandom(8192))


def main():
    pairs = {}
    with open(PAIRS, encoding="utf-8") as f:
        for line in f:
            cut = line.split("#")[0].split()
            if cut:
                pairs[cut[0]] = cut[1]

    with open(BUNDLE, "rb") as f:
        original = f.read()
    work = tempfile.mkdtemp(prefix="obbtest")
    obb = os.path.join(work, "main.203897.com.axlebolt.standoff2.obb")
    build_obb(obb, original)
    pristine, size = digest(obb), os.path.getsize(obb)
    with zipfile.ZipFile(obb) as zf:
        before = {n: zf.read(n) for n in zf.namelist() if n != ENTRY}

    out = subprocess.run([sys.executable, os.path.join(HERE, "remap_skin.py"), obb,
                          "--pairs", PAIRS, "--apply"], capture_output=True, text=True,
                         encoding="utf-8", errors="replace",
                         env=dict(os.environ, PYTHONIOENCODING="utf-8"))
    print(out.stdout + out.stderr)
    assert out.returncode == 0, "remap_skin exited " + str(out.returncode)

    assert os.path.getsize(obb) == size, "the archive changed length"
    with zipfile.ZipFile(obb) as zf:
        # testzip() re-reads every entry and compares its CRC, so both copies of the
        # checksum - local header and central directory - have to be right.
        assert zf.testzip() is None, "a CRC in the patched archive does not match"
        for name, was in before.items():
            assert zf.read(name) == was, name + " moved or was overwritten"
        patched = zf.read(ENTRY)
    assert patched != original, "the slot still holds the old bundle"
    assert len(patched) == len(original), "the slot changed size"
    seen = remap_skin.verify(patched, pairs)
    assert set(seen) == set(pairs), sorted(set(pairs) - set(seen))
    # The padding is what the client has to ignore, so prove a reader can: this is the
    # padded slot straight out of the zip, not the trimmed bundle remap_skin wrote.
    assert sum(1 for o in UnityPy.load(patched).objects) > 0, "no objects after padding"

    backups = [n for n in os.listdir(work) if n.endswith(".orig")]
    assert len(backups) == 1, backups
    restore = subprocess.run([sys.executable, os.path.join(HERE, "remap_skin.py"), obb,
                              "--restore"], capture_output=True, text=True)
    print(restore.stdout + restore.stderr)
    assert restore.returncode == 0
    assert digest(obb) == pristine, "restore did not give back the original bytes"
    assert not [n for n in os.listdir(work) if n.endswith(".orig")], "backup left behind"

    print("ok: %d pairs patched in place, %d rows verified, restore is byte-exact"
          % (len(pairs), sum(seen.values())))


if __name__ == "__main__":
    main()

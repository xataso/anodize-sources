#!/usr/bin/env python3
"""Proves a repainted bundle still is a bundle, inside a fake OBB.

flatten_world hand-writes ASTC blocks and pushes them back into an archive the phone
cannot cheaply re-download, and every way this fails is quiet. A void-extent block with
one bit wrong decodes to noise that looks like a working mod until the game is in your
hands; a texture whose byte length shifted breaks the mip chain the client reads from
m_StreamData, not from the pixels; a wrong CRC offset leaves an archive that only the
Android package manager complains about.

So the checks here are the four claims the tool makes: the colour is exactly the colour
asked for, every declared length is untouched, textures nobody asked for keep their
pixels to the byte, and --restore gives back the original sha256.

    python tools/test_flatten.py
"""
import hashlib
import os
import subprocess
import sys
import tempfile
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import flatten_world  # noqa: E402  (path has to be set first)

import UnityPy  # noqa: E402

BUNDLE = os.path.join(os.environ["LOCALAPPDATA"], "Temp", "so2",
                      "builtincollections_shared_weapons.bundle")
ENTRY = "assets/bin/Data/6f/builtincollections_shared_weapons.bundle"
PAINT = "USP|karambit|Flock"          # three of the fifteen, so the other twelve testify
KEEP = "VAL_PatternMask"              # one of the twelve, checked byte for byte


def digest(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def build_obb(path, bundle):
    """A Unity OBB stores every entry, never deflates, which is what makes this work.

    The filler after the bundle is the point of the third entry: a patch that miscounts
    a length would eat into it, and reading it back byte for byte is how that shows.
    """
    with zipfile.ZipFile(path, "w", zipfile.ZIP_STORED) as zf:
        zf.writestr("assets/bin/Data/globalgamemanagers", os.urandom(4096))
        zf.writestr(ENTRY, bundle)
        zf.writestr("assets/bin/Data/level0", os.urandom(8192))


def survey(blob):
    """name -> (everything the client reads about the texture, hash of its pixels).

    The tuple is the half that must never move. Width, format, mip count and the span in
    the .resS are what the engine trusts when it uploads the texture; the pixels are the
    only half this tool is allowed to touch.
    """
    out = {}
    for obj in UnityPy.load(blob).objects:
        if obj.type.name != "Texture2D":
            continue
        tree = obj.read_typetree()
        stream = tree["m_StreamData"]
        shape = (tree["m_Width"], tree["m_Height"], tree["m_TextureFormat"],
                 tree.get("m_MipCount"), tree.get("m_CompleteImageSize"),
                 stream["offset"], stream["size"], len(tree["image data"]))
        pixels = obj.read().image.convert("RGB")
        out[tree["m_Name"]] = (shape, hashlib.sha256(pixels.tobytes()).hexdigest(),
                               pixels.getcolors(2))
    return out


def run(*args):
    out = subprocess.run([sys.executable, os.path.join(HERE, "flatten_world.py")]
                         + list(args), capture_output=True, text=True,
                         encoding="utf-8", errors="replace",
                         env=dict(os.environ, PYTHONIOENCODING="utf-8"))
    print(out.stdout + out.stderr)
    assert out.returncode == 0, "flatten_world exited " + str(out.returncode)


def main():
    with open(BUNDLE, "rb") as f:
        original = f.read()
    before = survey(original)
    assert before[KEEP][2] is None, KEEP + " was already flat, pick another witness"

    work = tempfile.mkdtemp(prefix="painttest")
    obb = os.path.join(work, "main.203897.com.axlebolt.standoff2.obb")
    build_obb(obb, original)
    pristine, size = digest(obb), os.path.getsize(obb)
    with zipfile.ZipFile(obb) as zf:
        neighbours = {n: zf.read(n) for n in zf.namelist() if n != ENTRY}

    run(obb, "--entry", "shared_weapons", "--only", PAINT, "--apply")

    assert os.path.getsize(obb) == size, "the archive changed length"
    with zipfile.ZipFile(obb) as zf:
        # testzip() re-reads every entry and compares its CRC, so both copies of the
        # checksum - local header and central directory - have to be right.
        assert zf.testzip() is None, "a CRC in the patched archive does not match"
        for name, was in neighbours.items():
            assert zf.read(name) == was, name + " moved or was overwritten"
        patched = zf.read(ENTRY)
    assert len(patched) == len(original), "the slot changed size"

    after = survey(patched)
    assert set(after) == set(before), sorted(set(before) ^ set(after))
    repainted = []
    for name, (shape, pixels, colours) in after.items():
        assert shape == before[name][0], (name, "the client-visible header moved",
                                          before[name][0], shape)
        if flatten_world.re.search(PAINT, name, flatten_world.re.I):
            want = flatten_world.colour_for(name, None)
            assert colours and len(colours) == 1, (name, "not one colour", colours)
            assert colours[0][1] == want, (name, colours[0][1], want)
            repainted.append(name)
        else:
            assert pixels == before[name][1], name + " lost pixels nobody asked about"
    assert len(repainted) == 3, repainted

    backups = [n for n in os.listdir(work) if n.endswith(".orig")]
    assert len(backups) == 1, backups
    run(obb, "--restore")
    assert digest(obb) == pristine, "restore did not give back the original bytes"
    assert not [n for n in os.listdir(work) if n.endswith(".orig")], "backup left behind"

    print("ok: %d/%d текстур перекрашено в точный цвет, %d не тронуты, "
          "заголовки на месте, restore побайтовый"
          % (len(repainted), len(after), len(after) - len(repainted)))


if __name__ == "__main__":
    main()

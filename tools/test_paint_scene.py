#!/usr/bin/env python3
"""Proves a repainted scene really is the colour it was asked for, no phone involved.

paint_scene rewrites LZ4 blocks by hand at fixed lengths, and every way that fails is
quiet. A match one byte off decodes to noise; a block boundary landing mid-ASTC-block
paints half a cell; a length that misses by one shifts 800 MB of bundle and the game
just stops loading. So this rebuilds the patched .resS out of the bytes that would go on
the phone, decodes the pixels with a real ASTC decoder, and checks the four claims:

  the painted textures come out exactly one colour, and it is the colour computed for
  the name; the textures nobody asked for keep their pixels to the byte; nothing outside
  the painted spans moved at all; and the block table the run has to agree with is not
  inside the run.

    python tools/test_paint_scene.py [path\\to\\main.obb]
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from flatten_world import ASTC, colour_for, void_extent  # noqa: E402
from lz4_exact import PERIOD  # noqa: E402
from paint_scene import census, plan, scene  # noqa: E402
from peek_unityfs import carve, locate  # noqa: E402

import texture2ddecoder  # noqa: E402

OBB = os.path.join(os.path.expanduser("~"), "so2", "main.obb")
SCENE = 12
PAINT = r"1_Brick_D|3_Wood_wall_D|7_Asphalt_D"   # three of nineteen, so sixteen testify
KEEP = "Lightmap-0_comp_light"                   # one of the sixteen, checked byte for byte


def resS(f, at, blocks, starts, nodes, name, patch=None):
    """One inner file rebuilt, optionally with the patched run standing in for the OBB.

    A block is wholly inside the run or wholly outside it - the run is a whole number of
    blocks - so choosing per block is enough, and choosing at all is what makes this an
    independent read rather than a copy of what paint_scene already believes.
    """
    loc = locate(blocks, nodes, name)
    chunk = bytearray()
    for i in range(loc["first"], loc["last"] + 1):
        off, size = at + starts[i][1], blocks[i][1]
        if patch and patch["at"] <= off and off + size <= patch["at"] + patch["run"]:
            cut = off - patch["page"]
            chunk += patch["patched"][cut:cut + size]
        else:
            f.seek(off)
            chunk += f.read(size)
    return carve(bytes(chunk), blocks, loc)


def one_colour(pixels, footprint, width, height):
    """The single colour a repainted mip 0 decodes to, or the count of colours if not one.

    Decoding is the point of this check. The bytes can be compared against void_extent
    all day and still be wrong about what a GPU makes of them - only a decoder says
    whether 0xfc 0xfd really means "this block is one colour" at this footprint.
    """
    bw, bh = (int(v) for v in footprint.split("x"))
    need = -(-width // bw) * -(-height // bh) * 16
    raw = texture2ddecoder.decode_astc(pixels[:need], width, height, bw, bh)
    seen = {raw[i:i + 4] for i in range(0, len(raw), 4)}
    if len(seen) != 1:
        return len(seen)
    bgra = seen.pop()
    return (bgra[2], bgra[1], bgra[0])


def main():
    obb = sys.argv[1] if len(sys.argv) > 1 else OBB
    if not os.path.exists(obb):
        sys.exit("no local OBB at %s - pass the path" % obb)
    want = re.compile(PAINT)

    f, at, blocks, nodes, starts, assets = scene(obb, SCENE)
    rows = {r["name"]: r for r in census(assets)}
    before = resS(f, at, blocks, starts, nodes, "sharedassets%d.assets.resS" % SCENE)

    p = plan(obb, SCENE, lambda n: bool(want.search(n)), None)
    assert not p["dropped"], p["dropped"]
    assert not p["skip"], p["skip"]
    painted = sorted(s["name"] for s in p["painted"])
    assert len(painted) == 3, painted

    after = resS(f, at, blocks, starts, nodes, "sharedassets%d.assets.resS" % SCENE, p)
    f.close()
    assert len(after) == len(before), (len(after), len(before))

    # The whole file is compared against one built from the original plus the fills, rather
    # than scanned for differing indices: a single equality settles both halves of the claim
    # at once - the painted spans are exactly their fill, and nothing else moved by a byte.
    want = bytearray(before)
    changed = 0
    for name in painted:
        r = rows[name]
        colour = colour_for(name, None)
        lo, hi = r["at"], r["at"] + r["bytes"]
        want[lo:hi] = void_extent(colour) * ((hi - lo) // PERIOD)
        changed += hi - lo
        got = one_colour(after[lo:hi], ASTC[r["fmt"]], r["w"], r["h"])
        assert got == colour, (name, got, colour)
        print("  %-24s %-5s %4dx%-4d -> #%02x%02x%02x" % ((name, ASTC[r["fmt"]],
                                                           r["w"], r["h"]) + colour))

    keep = rows[KEEP]
    cut = slice(keep["at"], keep["at"] + keep["bytes"])
    assert after[cut] == before[cut], KEEP + " lost pixels"
    assert after != before, "nothing changed at all"
    assert after == bytes(want), "bytes moved outside the painted textures"

    # Block 0's compressed bytes start at `at`, so a run beginning there or later cannot
    # have reached back over the header or the block table.
    assert p["at"] >= at, "the run reaches into the bundle header"
    print("ok: %d текстур ровно в свой цвет, %s побайтово на месте, %d B изменено "
          "только внутри них, таблица блоков не тронута"
          % (len(painted), KEEP, changed))


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    main()

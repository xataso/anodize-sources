#!/usr/bin/env python3
"""Repaints every matching texture of one map inside the OBB, compressed blocks and all.

raw_repaint could only reach the 21 blocks the bundle happened to store uncompressed -
eleven of them inside map pixels, eight consecutively in Province. That was the right
first question (does the game load an edited OBB at all) and the wrong shape for a map:
a scene's textures are spread over hundreds of LZ4HC blocks, and the eight raw ones
cover a few percent of one of them.

What lifts the limit is lz4_exact: a block can be re-emitted at the byte-exact length it
had, so the block table never moves and the patch stays an in-place overwrite of one
contiguous run. Everything else here is bookkeeping around that.

Whole textures at a time, and all of them in one pass, for a reason. A block cut can
land in the middle of an ASTC block, so one texture's pixels can straddle two LZ4
blocks; if one of the pair were patched and the other not, that ASTC block decodes to
noise. So a block that cannot be hit exactly takes every texture touching it back out
of the run, and the loop runs again until what is left is all-or-nothing per texture.

    python tools/paint_scene.py main.obb --scene 12 --list
    python tools/paint_scene.py main.obb --scene 12 --only 'Wall|Floor|Concrete'
    python tools/paint_scene.py main.obb --scene 12 --only 'Wall|Floor' --flat 808080 --apply
    python tools/raw_repaint.py main.obb --undo        # one undo path for both tools
"""
import argparse
import bisect
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from flatten_world import ASTC, OTHER, colour_for, void_extent  # noqa: E402
from lz4_exact import PERIOD, encode_exact  # noqa: E402
from peek_unityfs import (blob, carve, from_obb, header, inflate, locate,  # noqa: E402
                          payload, spans, table)
from raw_repaint import PAGE, push  # noqa: E402

import UnityPy  # noqa: E402


def census(assets):
    """Every Texture2D of a carved scene table, with what it would take to repaint it.

    Which textures are the world is the one thing this cannot work out on its own - a
    Texture2D carries no hint of the material that samples it - so the names get printed
    and a human picks the pattern. That is also the guard that keeps a face out of a run
    meant for concrete.
    """
    out = []
    for obj in UnityPy.load(assets).objects:
        if obj.type.name != "Texture2D":
            continue
        tree = obj.read_typetree()
        stream = tree["m_StreamData"]
        out.append({"name": tree["m_Name"], "w": tree["m_Width"], "h": tree["m_Height"],
                    "fmt": tree["m_TextureFormat"], "res": stream["path"].split("/")[-1],
                    "at": stream["offset"], "bytes": stream["size"]})
    return out


def paintable(rows, wanted, flat):
    """The textures a void-extent fill can reach, and one reason each for the rest."""
    keep, skip = [], {}
    for r in rows:
        if not wanted(r["name"]):
            continue
        if r["fmt"] not in ASTC:
            skip[r["name"]] = OTHER.get(r["fmt"], "формат %d" % r["fmt"])
        elif not r["bytes"]:
            skip[r["name"]] = "пиксели в таблице, не в .resS"
        elif r["bytes"] % PERIOD:
            skip[r["name"]] = "%d байт не кратны блоку ASTC" % r["bytes"]
        else:
            keep.append(dict(r, colour=colour_for(r["name"], flat)))
    return keep, skip


def fills(nodes, keep):
    """Each texture's pixels as a span in the bundle's uncompressed space.

    m_StreamData counts from the start of the .resS; blocks count from the start of the
    bundle. Adding the node's own offset is what puts the two in the same space, and it
    is read off the directory rather than assumed - the .resS a texture names is not
    always the one belonging to the scene it was carved from.
    """
    at = {n[0]: n[1] for n in nodes}
    out = []
    for r in keep:
        base = at.get(r["res"])
        if base is None:
            continue
        out.append({"name": r["name"], "colour": r["colour"], "lo": base + r["at"],
                    "hi": base + r["at"] + r["bytes"]})
    return sorted(out, key=lambda f: f["lo"])


def touching(blocks, starts, span):
    """Which blocks hold any byte of one span."""
    plain = [p for p, _ in starts]
    first = bisect.bisect_right(plain, span["lo"]) - 1
    last = bisect.bisect_right(plain, span["hi"] - 1) - 1
    return range(first, last + 1)


def stamp(plain, block_at, span, lo, hi):
    """Write one span's fill into a decompressed block, keeping the ASTC grid's phase.

    A 131072-byte block boundary can fall in the middle of an ASTC block, so the piece
    of a span that lands in this block does not begin at the start of the pattern. The
    phase is measured from the texture's own first byte, which is the only anchor the
    grid has.
    """
    cell = void_extent(span["colour"])
    phase = (block_at + lo - span["lo"]) % PERIOD
    tile = cell * ((hi - lo) // PERIOD + 2)
    plain[lo:hi] = tile[phase:phase + hi - lo]


def repack(f, at, blocks, starts, spans_):
    """New compressed bytes for the whole run of blocks these spans touch.

    The run comes back the length it went in, so the block table stays untouched and the
    write is an overwrite. Blocks nobody asked about are copied over still compressed -
    decoding and re-emitting them would be work whose best case is the bytes it started
    with.
    """
    touched = {}
    for span in spans_:
        for i in touching(blocks, starts, span):
            touched.setdefault(i, []).append(span)
    first, last = min(touched), max(touched)
    run_at = at + starts[first][1]
    f.seek(run_at)
    raw = f.read(sum(blocks[i][1] for i in range(first, last + 1)))

    out, pos, bad = bytearray(), 0, []
    for i in range(first, last + 1):
        un, pk, flags = blocks[i]
        chunk, pos = raw[pos:pos + pk], pos + pk
        if i not in touched:
            out += chunk
            continue
        plain = bytearray(inflate(chunk, un, flags & 0x3f))
        local = []
        for span in touched[i]:
            lo = max(span["lo"], starts[i][0]) - starts[i][0]
            hi = min(span["hi"], starts[i][0] + un) - starts[i][0]
            stamp(plain, starts[i][0], span, lo, hi)
            local.append((lo, hi))
        if not flags & 0x3f:
            # Already stored: the block's compressed bytes are the plain ones.
            assert len(plain) == pk, (i, len(plain), pk)
            out += bytes(plain)
            continue
        fresh = encode_exact(bytes(plain), local, pk)
        if fresh is None:
            bad.append(i)
            out += chunk
            continue
        out += fresh
    assert len(out) == len(raw), (len(out), len(raw))
    return bytes(out), run_at, bad


def scene(obb_path, number):
    """The bundle's tables, plus one scene's asset file carved out of the OBB in place."""
    head, tail, base, f = from_obb(obb_path)
    h = header(head)
    blocks, nodes = table(inflate(blob(h, head, tail), h["unpacked"], h["flags"] & 0x3f))
    at = base + payload(h)
    loc = locate(blocks, nodes, "sharedassets%d.assets" % number)
    f.seek(at + loc["at"])
    return f, at, blocks, nodes, list(spans(blocks)), carve(f.read(loc["bytes"]),
                                                            blocks, loc)


def plan(obb_path, number, wanted, flat):
    """Which bytes of the OBB change, and what the patched page range looks like.

    The dropping loop is the whole reason this is a loop at all. A block that will not
    come back at its own length takes down every texture with a byte in it, and a texture
    leaving the run can be the last one holding some other block, so the set has to
    settle rather than be computed once.
    """
    f, at, blocks, nodes, starts, assets = scene(obb_path, number)
    keep, skip = paintable(census(assets), wanted, flat)
    todo, dropped, run = fills(nodes, keep), {}, None

    while todo:
        run, run_at, bad = repack(f, at, blocks, starts, todo)
        if not bad:
            break
        run, stuck, left = None, set(bad), []
        for span in todo:
            hit = stuck.intersection(touching(blocks, starts, span))
            if hit:
                dropped[span["name"]] = "блок %d не сжимается в свою длину" % min(hit)
            else:
                left.append(span)
        if len(left) == len(todo):
            break               # the bad blocks belong to nobody; spinning would not help
        todo = left

    if run is None:
        f.close()
        return {"painted": [], "skip": skip, "dropped": dropped}

    page_lo = run_at - run_at % PAGE
    page_hi = -(-(run_at + len(run)) // PAGE) * PAGE
    f.seek(page_lo)
    orig = f.read(page_hi - page_lo)
    patched = bytearray(orig)
    cut = run_at - page_lo
    patched[cut:cut + len(run)] = run
    f.close()

    # The offsets above are the whole tool, so they check themselves: the pages differ
    # from the original in exactly the rewritten run and nowhere else.
    assert len(patched) == len(orig) == page_hi - page_lo
    assert bytes(patched[:cut]) == orig[:cut]
    assert bytes(patched[cut + len(run):]) == orig[cut + len(run):]
    assert bytes(patched[cut:cut + len(run)]) == run
    return {"painted": todo, "skip": skip, "dropped": dropped, "at": run_at,
            "run": len(run), "page": page_lo, "orig": bytes(orig),
            "patched": bytes(patched)}


def main():
    # Run by hand from a Windows console, where the default code page cannot spell any of
    # the words below. flatten_world gets away without this because a test drives it.
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("obb", help="a pristine local copy of the game's OBB")
    ap.add_argument("--scene", type=int, required=True,
                    help="sharedassetsN, N as in the scene list")
    ap.add_argument("--list", action="store_true", help="print texture names and formats")
    ap.add_argument("--only", metavar="RE", help="repaint textures whose name matches")
    ap.add_argument("--skip", metavar="RE", help="never touch names matching this")
    ap.add_argument("--all", action="store_true", help="every texture in the scene")
    ap.add_argument("--flat", metavar="RRGGBB", help="one colour everywhere instead of "
                                                     "a colour per texture")
    ap.add_argument("--apply", action="store_true", help="write it to the phone")
    args = ap.parse_args()

    if args.list:
        rows = census(scene(args.obb, args.scene)[5])
        print("%s: %d текстур" % ("sharedassets%d.assets" % args.scene, len(rows)))
        for r in sorted(rows, key=lambda r: -r["bytes"]):
            print("  %-44s %5dx%-5d %-6s %9d B  %s" % (
                r["name"], r["w"], r["h"], ASTC.get(r["fmt"], OTHER.get(r["fmt"],
                str(r["fmt"]))), r["bytes"], r["res"] if r["bytes"] else "в таблице"))
        return

    flat = None
    if args.flat:
        raw = args.flat.lstrip("#")
        if len(raw) != 6:
            sys.exit("--flat wants six hex digits, e.g. 808080")
        flat = tuple(int(raw[i:i + 2], 16) for i in (0, 2, 4))

    only = re.compile(args.only, re.I) if args.only else None
    skip = re.compile(args.skip, re.I) if args.skip else None
    if not only and not args.all:
        sys.exit("need --only RE (or --all) - repainting a scene blind is not a plan")

    def wanted(name):
        if skip and skip.search(name):
            return False
        return True if args.all else bool(only.search(name))

    p = plan(args.obb, args.scene, wanted, flat)
    for name in sorted(p["skip"]):
        print("  пропуск %s: %s" % (name, p["skip"][name]))
    for name in sorted(p["dropped"]):
        print("  выпало %s: %s" % (name, p["dropped"][name]))
    if not p["painted"]:
        return print("нечего перекрашивать")

    for span in sorted(p["painted"], key=lambda s: s["name"]):
        print("  %-44s #%02x%02x%02x  %8d B" % ((span["name"],) + span["colour"]
                                                + (span["hi"] - span["lo"],)))
    print("%d текстур, %d B блоков переписано на своей длине at OBB byte %d"
          % (len(p["painted"]), p["run"], p["at"]))
    print("page run %d + %d B" % (p["page"], len(p["patched"])))
    if not args.apply:
        return print("dry run - add --apply to write it")

    where = os.path.dirname(os.path.abspath(args.obb))
    undo = os.path.join(where, "anodize_undo_%d.bin" % p["page"])
    if not os.path.exists(undo):
        with open(undo, "wb") as f:
            f.write(p["orig"])
        print("saved the originals to %s" % os.path.basename(undo))
    push(where, p["page"], p["patched"], "paint")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Repaints one texture inside the game's bundle without re-compressing anything.

data.unity3d is 809 MB of LZ4HC blocks, and rewriting a texture that lives in a
compressed block means re-emitting the block, keeping the sum of a run's compressed
sizes constant, and fixing the block table. Twenty-one of the 9306 blocks were stored
raw, though, and eleven of those sit inside the pixel blobs of maps - eight of them
consecutively, in Province. In a stored block the bundle's uncompressed byte N *is*
byte N of the file, so a repaint there is one overwrite of the same length: no encoder,
no block table, no size arithmetic. That makes it the cheapest possible answer to the
only question that matters before any of the rest gets built - does Standoff 2 load an
edited OBB, and does the new colour actually reach the screen.

What lands on the phone is written at a 4096-aligned offset with the untouched original
bytes carried along at both ends. dd at bs=1 would be a million write syscalls through
FUSE; the ASTC grid here sits at absolute offsets 4 mod 16, so no aligned offset is ever
block-aligned, and padding the range is the way out of that instead of a slow write.

    python tools/raw_repaint.py main.obb --scene 12 --tex 1_Brick_D --flat ff00ff
    python tools/raw_repaint.py main.obb --scene 12 --tex 1_Brick_D --flat ff00ff --apply
    python tools/raw_repaint.py main.obb --undo
"""
import argparse
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from flatten_world import ASTC, void_extent  # noqa: E402
from peek_unityfs import (blob, carve, from_obb, header, inflate, locate,  # noqa: E402
                          payload, spans, table)

import UnityPy  # noqa: E402

ADB = os.path.expandvars(r"%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe")
OBB = "/sdcard/Android/obb/com.axlebolt.standoff2/main.203897.com.axlebolt.standoff2.obb"
GAME = "com.axlebolt.standoff2"
PAGE = 4096


def adb(*args, binary=False):
    out = subprocess.run([ADB, *args], capture_output=True)
    if out.returncode:
        sys.exit("adb %s failed: %s" % (args[0], out.stderr.decode(errors="replace")))
    return out.stdout if binary else out.stdout.decode(errors="replace").strip()


def stored_span(blocks, plain_at):
    """The uncompressed-space range of the stored-block run containing plain_at.

    Also the packed offset of its first byte, because that is what turns a position in
    the bundle's decompressed pixels into a position in the file on disk. The two only
    track each other inside a run of stored blocks, which is exactly why the run has to
    be walked rather than assumed.
    """
    starts = list(spans(blocks))
    here = max(i for i, (plain, _) in enumerate(starts) if plain <= plain_at)
    if blocks[here][2] & 0x3f:
        return None
    first = last = here
    while first > 0 and not blocks[first - 1][2] & 0x3f:
        first -= 1
    while last + 1 < len(blocks) and not blocks[last + 1][2] & 0x3f:
        last += 1
    return (starts[first][0], starts[last][0] + blocks[last][0], starts[first][1])


def texture(scene_assets, name):
    """(resS offset, byte length, format) of one texture in a carved scene table."""
    for obj in UnityPy.load(scene_assets).objects:
        if obj.type.name != "Texture2D":
            continue
        tree = obj.read_typetree()
        if tree["m_Name"] != name:
            continue
        stream = tree["m_StreamData"]
        if not stream["size"]:
            sys.exit("%s keeps its pixels inside the table, not in the .resS" % name)
        return stream["offset"], stream["size"], tree["m_TextureFormat"]
    sys.exit("no texture called %r in that scene" % name)


def plan(obb_path, scene, tex_name, rgb):
    """Which bytes of the OBB change, and what the patched page range looks like.

    The window is the intersection of three things: where this texture's pixels are,
    which of those bytes the bundle happens to store uncompressed, and the 16-byte ASTC
    grid measured from the texture's own first byte. Clipping to that grid is not
    pedantry - half an ASTC block overwritten is a block that decodes to noise, and noise
    on a wall looks like a working mod until the phone is in your hand.
    """
    head, tail, base, f = from_obb(obb_path)
    h = header(head)
    blocks, nodes = table(inflate(blob(h, head, tail), h["unpacked"], h["flags"] & 0x3f))

    loc = locate(blocks, nodes, "sharedassets%d.assets" % scene)
    f.seek(base + payload(h) + loc["at"])
    assets = carve(f.read(loc["bytes"]), blocks, loc)
    off, size, fmt = texture(assets, tex_name)
    if fmt not in ASTC:
        sys.exit("%s is format %d, not ASTC - a void-extent block means nothing to it"
                 % (tex_name, fmt))

    res = [n for n in nodes if n[0] == "sharedassets%d.assets.resS" % scene][0]
    tex_plain = res[1] + off
    run = stored_span(blocks, tex_plain)
    if run is None:
        sys.exit("%s starts inside a compressed block - this tool is the easy case only"
                 % tex_name)
    lo = max(tex_plain, run[0])
    hi = min(tex_plain + size, run[1])
    lo += -(lo - tex_plain) % 16          # forward to the next whole ASTC block
    hi -= (hi - tex_plain) % 16
    if hi - lo < 16:
        sys.exit("only %d bytes of %s are stored raw" % (hi - lo, tex_name))

    # Inside a stored run the packed offset moves byte for byte with the plain one.
    at = base + payload(h) + run[2] + (lo - run[0])
    fill = void_extent(rgb) * ((hi - lo) // 16)
    page_lo = at - at % PAGE
    page_hi = -(-(at + len(fill)) // PAGE) * PAGE
    f.seek(page_lo)
    orig = f.read(page_hi - page_lo)
    patched = bytearray(orig)
    patched[at - page_lo:at - page_lo + len(fill)] = fill
    f.close()

    # The arithmetic above is the whole tool, so it checks itself: the patched pages
    # differ from the original in exactly the filled span and nowhere else.
    assert len(patched) == len(orig) == page_hi - page_lo
    assert bytes(patched[:at - page_lo]) == orig[:at - page_lo]
    assert bytes(patched[at - page_lo + len(fill):]) == orig[at - page_lo + len(fill):]
    assert bytes(patched[at - page_lo:at - page_lo + len(fill)]) == fill
    assert (lo - tex_plain) % 16 == 0 and len(fill) % 16 == 0
    return {"tex": tex_name, "size": size, "fmt": ASTC[fmt], "at": at, "fill": len(fill),
            "page": page_lo, "orig": bytes(orig), "patched": bytes(patched),
            "part": (hi - lo) / size}


def push(where, page, data, tag):
    """Write one page-aligned run into the OBB on the phone and read it back.

    The game is stopped first: it keeps the OBB open while it runs, and a map loaded
    from half-old bytes would fail in a way that says nothing about whether the patch
    itself is sound. The read-back is not ceremony either - dd reports success on a
    short write to a FUSE mount, so proof has to come back over the cable.
    """
    local = os.path.join(where, "anodize_%s.bin" % tag)
    with open(local, "wb") as f:
        f.write(data)
    adb("push", local, "/data/local/tmp/anodize_patch.bin")
    adb("shell", "am", "force-stop", GAME)
    print(adb("shell", "dd if=/data/local/tmp/anodize_patch.bin of=%s bs=%d seek=%d "
                       "count=%d conv=notrunc 2>&1" % (OBB, PAGE, page // PAGE,
                                                       len(data) // PAGE)))
    back = adb("exec-out", "dd if=%s bs=%d skip=%d count=%d 2>/dev/null"
               % (OBB, PAGE, page // PAGE, len(data) // PAGE), binary=True)
    if back != data:
        sys.exit("the phone read back %d bytes that do not match - the OBB is now in an "
                 "unknown state, restore it with: adb push <local copy>" % len(back))
    print("read back %d bytes, identical" % len(back))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("obb", help="a pristine local copy of the game's OBB")
    ap.add_argument("--scene", type=int, help="sharedassetsN, N as in the scene list")
    ap.add_argument("--tex", help="texture name inside that scene")
    ap.add_argument("--flat", default="ff00ff", metavar="RRGGBB")
    ap.add_argument("--apply", action="store_true", help="write it to the phone")
    ap.add_argument("--undo", action="store_true", help="put the saved originals back")
    args = ap.parse_args()

    # The undo record and the staged patch live beside the pristine OBB copy, because
    # that copy is the last line of rollback and the three belong in one place.
    where = os.path.dirname(os.path.abspath(args.obb))

    if args.undo:
        undone = 0
        for name in sorted(os.listdir(where)):
            if not (name.startswith("anodize_undo_") and name.endswith(".bin")):
                continue
            with open(os.path.join(where, name), "rb") as f:
                data = f.read()
            page = int(name[len("anodize_undo_"):-len(".bin")])
            print("%s: %d bytes back at %d" % (name, len(data), page))
            push(where, page, data, "patch_undo")
            undone += 1
        return print("nothing to undo" if not undone else "restored %d run(s)" % undone)

    if not args.scene or not args.tex:
        sys.exit("need --scene N and --tex NAME, or --undo")
    raw = args.flat.lstrip("#")
    if len(raw) != 6:
        sys.exit("--flat wants six hex digits, e.g. ff00ff")
    rgb = tuple(int(raw[i:i + 2], 16) for i in (0, 2, 4))

    p = plan(args.obb, args.scene, args.tex, rgb)
    print("%s  %s  %d B total" % (p["tex"], p["fmt"], p["size"]))
    print("fill #%02x%02x%02x over %d B at OBB byte %d - %.0f%% of the texture, "
          "mip 0 first" % (rgb + (p["fill"], p["at"], p["part"] * 100)))
    print("page run %d + %d B" % (p["page"], len(p["patched"])))
    if not args.apply:
        return print("dry run - add --apply to write it")

    undo = os.path.join(where, "anodize_undo_%d.bin" % p["page"])
    if not os.path.exists(undo):
        with open(undo, "wb") as f:
            f.write(p["orig"])
        print("saved the originals to %s" % os.path.basename(undo))
    push(where, p["page"], p["patched"], "patch")


if __name__ == "__main__":
    main()



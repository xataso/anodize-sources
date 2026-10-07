#!/usr/bin/env python3
"""Repaints the game's own textures to one flat colour each, in place, inside the OBB.

Walls stay walls. This changes what a surface is painted with, never whether it is
drawn or whether you can see through it - the same thing the game's lowest graphics
preset does to itself, only further, and only in this phone's copy of the files.

Nothing is re-encoded. ASTC has a block type meant for exactly this: a void-extent
block is 128 bits that decode to a single colour, whatever the footprint, so a
repainted texture keeps its byte length to the byte. Length is what makes the rest
work - the mip chain stays valid, the .resS keeps its size, and the repacked bundle
still fits the OBB slot it came out of (solid blocks also compress far better than
photographs, so it comes out smaller than it went in).

The frame rate comes from the same place: a void-extent block is the cheapest thing
an ASTC decoder can be handed, and a 1 MB texture that is one colour costs the same
bandwidth as it did before only if the driver is asleep.

    python tools/flatten_world.py <obb> --list --entry 'level'
    python tools/flatten_world.py <obb> --only 'Wall|Floor|Concrete' --entry 'level0'
    python tools/flatten_world.py <obb> --only 'Wall|Floor' --flat 808080 --apply
    python tools/flatten_world.py <obb> --restore
"""
import argparse
import colorsys
import hashlib
import os
import re
import struct
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import remap_skin  # noqa: E402  (path has to be set first; slot/write_slot live there)

import UnityPy  # noqa: E402
from UnityPy.streams import EndianBinaryReader  # noqa: E402

# Footprint per Unity TextureFormat id: RGB variants first, then the RGBA ones in the
# same order. Only the footprint differs between them and a void-extent block does not
# care about the footprint, so the value is kept for the --list report alone.
ASTC = {48: "4x4", 49: "5x5", 50: "6x6", 51: "8x8", 52: "10x10", 53: "12x12",
        54: "4x4", 55: "5x5", 56: "6x6", 57: "8x8", 58: "10x10", 59: "12x12"}

# Just enough names to make a skip line readable. ETC2 can be done the same way later
# through its planar mode, which is the one ETC block that is exactly uniform.
OTHER = {3: "RGB24", 4: "RGBA32", 34: "ETC_RGB4", 45: "ETC2_RGB", 46: "ETC2_RGBA1",
         47: "ETC2_RGBA8", 30: "PVRTC_RGB2", 32: "PVRTC_RGB4", 10: "DXT1", 12: "DXT5"}


def void_extent(rgb):
    """One ASTC block that decodes to a single colour, at any footprint.

    bits[8:0] = 111111100 is what marks a void-extent block, bit 9 clear says LDR, the
    six 0xFF bytes are the "extent covers nothing" coordinates a decoder is told to
    ignore, and the tail is RGBA as four 16-bit channels. 257 is 65535/255, so an 8-bit
    colour lands exactly on its 16-bit twin instead of a rounding of it.
    """
    r, g, b = rgb
    return b"\xfc\xfd\xff\xff\xff\xff\xff\xff" + struct.pack(
        "<4H", r * 257, g * 257, b * 257, 0xffff)


def colour_for(name, flat):
    """A stable bright colour per texture name, or the one colour asked for.

    A hash poured straight into RGB gives mud: most random triples come out dark and
    grey and two neighbouring walls end up the same smudge. Hue off the hash with
    saturation and value pinned high keeps every surface separable at arm's length in
    daylight, which is the whole point of the coloured mode.
    """
    if flat:
        return flat
    hue = int.from_bytes(hashlib.sha1(name.encode()).digest()[:2], "big") / 65535.0
    r, g, b = colorsys.hsv_to_rgb(hue, 0.85, 0.95)
    return round(r * 255), round(g * 255), round(b * 255)


def repaint(raw, wanted, flat):
    """Fill every matching texture of one bundle with a single colour.

    Pixels usually do not live in the serialized file at all - they sit in a companion
    .resS blob inside the same bundle, at an offset and length the Texture2D carries.
    Every texture of a bundle shares that one blob, so it is read once, every span is
    overwritten in place, and it goes back as one piece; a per-texture rewrite would
    throw away the fifteen spans that came before it.
    """
    env = UnityPy.load(raw)
    cabs, done, skipped = {}, {}, {}
    for obj in env.objects:
        if obj.type.name != "Texture2D":
            continue
        tree = obj.read_typetree()
        name = tree["m_Name"]
        if not wanted(name):
            continue
        fmt = tree["m_TextureFormat"]
        if fmt not in ASTC:
            skipped[name] = OTHER.get(fmt, "формат " + str(fmt))
            continue
        colour = colour_for(name, flat)
        fill = void_extent(colour)
        stream = tree["m_StreamData"]
        if stream["size"]:
            cab = stream["path"].split("/")[-1]
            if cab not in cabs:
                cabs[cab] = bytearray(env.file.files[cab].bytes)
            off, size = stream["offset"], stream["size"]
            if size % 16:
                skipped[name] = "%d байт не кратны блоку" % size
                continue
            cabs[cab][off:off + size] = fill * (size // 16)
        else:
            data = tree["image data"]
            if not data or len(data) % 16:
                skipped[name] = "%d байт внутри файла" % len(data or b"")
                continue
            tree["image data"] = fill * (len(data) // 16)
            obj.save_typetree(tree)
        done[name] = colour

    for cab, blob in cabs.items():
        old = env.file.files[cab]
        patched = EndianBinaryReader(bytes(blob))
        # The node flag says where this file sits in the bundle's directory; a new
        # reader starts without one and the repack would drop the blob's kind.
        patched.flags = old.flags
        env.file.files[cab] = patched
    # LZMA for the same reason the skin patch uses it: the repacked bundle has to fit
    # back into the slot it came out of, and LZ4 comes out larger than the original.
    return env.file.save(packer="lzma"), done, skipped


def verify(blob, done):
    """Decode every repainted texture and prove it came out exactly one colour.

    A hand-built ASTC block that is subtly wrong decodes to noise, and noise on a wall
    looks like a working mod right up until the phone is in your hand - so the check
    runs on every build rather than on request.
    """
    seen = set()
    for obj in UnityPy.load(blob).objects:
        if obj.type.name != "Texture2D":
            continue
        tex = obj.read()
        want = done.get(tex.m_Name)
        if want is None:
            continue
        colours = tex.image.convert("RGB").getcolors(2)
        assert colours and len(colours) == 1, (tex.m_Name, colours)
        assert colours[0][1] == want, (tex.m_Name, colours[0][1], want)
        seen.add(tex.m_Name)
    assert seen == set(done), sorted(set(done) - seen)
    return len(seen)


def census(raw):
    """(name, width, height, format) for every texture in one bundle, for --list.

    Which textures are the world is the one thing this tool cannot work out on its own:
    a Texture2D carries no hint of the material that samples it. So the names get
    printed and a human picks the pattern - which is also the guard that keeps a
    weapon or a face out of a run meant for concrete.
    """
    out = []
    for obj in UnityPy.load(raw).objects:
        if obj.type.name != "Texture2D":
            continue
        tree = obj.read_typetree()
        fmt = tree["m_TextureFormat"]
        out.append((tree["m_Name"], tree["m_Width"], tree["m_Height"],
                    ASTC.get(fmt, OTHER.get(fmt, str(fmt)))))
    return out


def bundles(zf, pattern):
    """OBB entries worth opening. Hundreds of them are not bundles at all."""
    hits = [i.filename for i in zf.infolist() if i.filename.endswith(".bundle")]
    return [n for n in hits if pattern.search(n)] if pattern else hits


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("target", help="the game's OBB, or one bundle pulled out of it")
    ap.add_argument("--entry", metavar="RE", help="only OBB entries matching this")
    ap.add_argument("--list", action="store_true", help="print texture names and formats")
    ap.add_argument("--only", metavar="RE", help="repaint textures whose name matches")
    ap.add_argument("--skip", metavar="RE", help="never touch names matching this")
    ap.add_argument("--all", action="store_true", help="every texture in the bundle")
    ap.add_argument("--flat", metavar="RRGGBB", help="one colour everywhere instead of "
                                                     "a colour per texture")
    ap.add_argument("--apply", action="store_true", help="write into the OBB in place")
    ap.add_argument("--out", help="where to drop the repainted bundle instead")
    ap.add_argument("--restore", action="store_true", help="put the backed-up slots back")
    args = ap.parse_args()

    if args.restore:
        return remap_skin.restore(args.target)

    flat = None
    if args.flat:
        raw = args.flat.lstrip("#")
        if len(raw) != 6:
            sys.exit("--flat wants six hex digits, e.g. 808080")
        flat = tuple(int(raw[i:i + 2], 16) for i in (0, 2, 4))

    only = re.compile(args.only, re.I) if args.only else None
    skip = re.compile(args.skip, re.I) if args.skip else None
    if not args.list and not only and not args.all:
        sys.exit("need --only RE (or --all) - repainting a whole OBB blind is not a plan")

    def wanted(name):
        if skip and skip.search(name):
            return False
        return True if args.all else bool(only and only.search(name))

    entry_re = re.compile(args.entry, re.I) if args.entry else None
    inside_obb = zipfile.is_zipfile(args.target)

    # Repainting happens while the archive is open for reading and the writes go in
    # afterwards, the same way the skin patch does it: one file handle rewriting a zip
    # another handle is still walking is a 3am bug waiting to be written. What that
    # costs is holding the repainted bundles in RAM until the loop ends, which is what
    # --entry is for - aim it at the map you are playing, not at all 1.6 GB.
    pending = []
    if inside_obb:
        with zipfile.ZipFile(args.target) as zf:
            names = bundles(zf, entry_re)
            print("%d бандлов к разбору" % len(names))
            for name in names:
                pending += review(args, name, zf.read(name), wanted, flat)
    else:
        with open(args.target, "rb") as f:
            pending += review(args, args.target, f.read(), wanted, flat)

    for entry, blob in pending:
        if args.apply and inside_obb:
            _, length, _ = remap_skin.slot(args.target, entry)
            print("%s: %d байт в слот на %d" % (entry, len(blob), length))
            print("  бэкап:", remap_skin.write_slot(args.target, entry, blob))
            continue
        out = args.out if args.out and len(pending) == 1 else \
            os.path.basename(entry) + ".painted"
        with open(out, "wb") as f:
            f.write(blob)
        print("  записал %s (%d байт)" % (out, len(blob)))


def review(args, entry, raw, wanted, flat):
    """List or repaint one bundle. Returns what still has to be written, if anything."""
    if args.list:
        rows = census(raw)
        if rows:
            print("\n%s - %d текстур" % (entry, len(rows)))
            for row in sorted(rows):
                print("  %-40s %5dx%-5d %s" % row)
        return []

    blob, done, skipped = repaint(raw, wanted, flat)
    for name in sorted(skipped):
        print("  пропуск %s: %s" % (name, skipped[name]))
    if not done:
        return []
    print("%s: %d текстур перекрашено, %d проверено"
          % (entry, len(done), verify(blob, done)))
    for name in sorted(done):
        print("  %-40s #%02x%02x%02x" % ((name,) + done[name]))
    return [(entry, blob)]


if __name__ == "__main__":
    main()




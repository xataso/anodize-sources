#!/usr/bin/env python3
"""Reads a UnityFS bundle's table of contents out of its first and last 256 KB.

data.unity3d in the Standoff 2 OBB is 809 MB and lives on a phone. Everything needed to
plan a repaint - what is inside, how big each piece is, how the blocks are compressed -
sits in a metadata blob at one end of the file or the other, so both ends travel and the
809 MB in between stays where it is. UnityPy cannot help here: it wants a whole bundle.

The layout, big-endian throughout:

    "UnityFS\\0" | version u32 | unityVersion cstr | unityRevision cstr
    size i64 | compressedBlocksInfoSize u32 | uncompressedBlocksInfoSize u32 | flags u32

    flags & 0x3f  how the blocks-info blob is compressed (0 none, 1 lzma, 2/3 lz4)
    flags & 0x40  the blob carries the directory as well as the block table
    flags & 0x80  the blob is at the end of the file, not right after the header
    flags & 0x200 pad the start of the data blocks out to a 16-byte boundary
    version >= 7  pad the start of the blob out to a 16-byte boundary

    blob: hash 16B | blockCount i32 | per block: uncompressed u32, compressed u32,
          flags u16 | nodeCount i32 | per node: offset i64, size i64, flags u32, path cstr

    python tools/peek_unityfs.py anodize_u3d_head.bin [anodize_u3d_tail.bin]
    python tools/peek_unityfs.py head.bin tail.bin --slice sharedassets28.assets
    python tools/peek_unityfs.py head.bin tail.bin --slice level28 --carve slice.bin
"""
import argparse
import io
import lzma
import os
import struct
import sys
import zipfile

import lz4.block

ENTRY = "assets/bin/Data/data.unity3d"   # where the bundle lives inside the OBB


def from_obb(path):
    """Both ends of the big bundle, plus where it starts, out of a whole OBB.

    Once the OBB itself is on this machine the two 256 KB dumps stop being the point -
    the same header and block table are readable in place, and the compressed range of
    any inner file is one seek away instead of a `head -c | tail -c` round trip through
    a phone. The offset is measured from the zip's local header rather than trusted:
    zipalign pads the extra field per entry, so the data does not begin where the name
    ends.
    """
    with zipfile.ZipFile(path) as z:
        entry = z.getinfo(ENTRY)
    f = open(path, "rb")
    f.seek(entry.header_offset)
    fields = struct.unpack("<IHHHHHIIIHH", f.read(30))
    if fields[3] != 0:
        sys.exit("the bundle is deflated inside this OBB - the offsets below assume stored")
    base = entry.header_offset + 30 + fields[9] + fields[10]
    f.seek(base)
    head = f.read(1 << 18)
    f.seek(base + entry.file_size - (1 << 18))
    return head, f.read(1 << 18), base, f


def cstr(f):
    out = bytearray()
    while (ch := f.read(1)) not in (b"\0", b""):
        out += ch
    return out.decode("utf-8", "replace")


def unpack(fmt, f):
    size = struct.calcsize(fmt)
    raw = f.read(size)
    if len(raw) < size:
        raise EOFError("the dump ends inside the header")
    return struct.unpack(fmt, raw)


def header(head):
    """Everything before the blocks-info blob, plus where that blob starts."""
    f = io.BytesIO(head)
    sig = cstr(f)
    if sig != "UnityFS":
        sys.exit("not a UnityFS bundle, signature says " + repr(sig))
    version, = unpack(">I", f)
    unity, revision = cstr(f), cstr(f)
    size, packed, unpacked, flags = unpack(">qIII", f)
    if version >= 7:
        # Unity aligns the payload to 16 bytes from 2019.4 on. Getting this wrong feeds
        # the decompressor a few bytes of nothing and it reports corrupt data.
        f.seek((f.tell() + 15) & ~15)
    return {"version": version, "unity": unity, "revision": revision, "size": size,
            "packed": packed, "unpacked": unpacked, "flags": flags, "at": f.tell()}


def blob(h, head, tail):
    """The compressed blocks-info bytes, from whichever end of the file holds them."""
    if not h["flags"] & 0x80:
        return head[h["at"]:h["at"] + h["packed"]]
    if tail is None:
        sys.exit("the block table is at the tail of the bundle - pass the tail dump too")
    start = h["size"] - h["packed"] - len(tail)
    if start < 0:
        sys.exit("the tail dump is %d bytes short of the block table" % -start)
    return tail[start:start + h["packed"]]


def inflate(raw, want, how):
    if how == 0:
        return raw
    if how in (2, 3):
        return lz4.block.decompress(raw, uncompressed_size=want)
    if how == 1:
        # Unity writes the five raw LZMA properties and no size field, which the standard
        # decoder refuses to guess at, so the size it already told us gets spliced in.
        return lzma.decompress(raw[:5] + struct.pack("<Q", want) + raw[5:],
                               format=lzma.FORMAT_ALONE)
    sys.exit("unknown blocks-info compression %d" % how)


HOW = {0: "none", 1: "lzma", 2: "lz4", 3: "lz4hc"}


def table(raw):
    """(blocks, nodes) out of the decompressed blob."""
    f = io.BytesIO(raw)
    f.read(16)                                   # hash of the uncompressed data
    blocks = [unpack(">IIH", f) for _ in range(unpack(">i", f)[0])]
    nodes = []
    for _ in range(unpack(">i", f)[0]):
        offset, size, flags = unpack(">qqI", f)
        nodes.append((cstr(f), offset, size, flags))
    return blocks, nodes


def spans(blocks):
    """Running (uncompressed start, compressed start) per block.

    A node is addressed in uncompressed space, but what has to be rewritten to change it
    is compressed bytes on disk. Carrying both counters is what turns "this texture blob"
    into "these blocks, this many megabytes".
    """
    plain = packed = 0
    for un, pk, _ in blocks:
        yield plain, packed
        plain, packed = plain + un, packed + pk


def payload(h):
    """Where block 0's compressed bytes begin, counted from the start of the bundle."""
    # The blocks-info blob is either right here, with the blocks after it, or parked at
    # the tail, in which case the blocks start the moment the header ends. Either way
    # flag 0x200 pads that start out to 16 bytes, and this bundle sets it: without the
    # six bytes of padding, lz4 gets fed junk and reports corrupt input.
    at = h["at"] if h["flags"] & 0x80 else h["at"] + h["packed"]
    return (at + 15) & ~15 if h["flags"] & 0x200 else at


def locate(blocks, nodes, name):
    """Which compressed byte range of the bundle has to travel to read one inner file.

    A node lives in uncompressed space; what exists on disk is whole blocks. So the
    range is the blocks that touch the node, from the first byte of the first one - and
    `skip` is how far into that decompressed run the node actually starts.
    """
    hit = [n for n in nodes if n[0] == name]
    if not hit:
        sys.exit("no file called %r inside - run without --slice for the list" % name)
    _, offset, size, _ = hit[0]
    starts = list(spans(blocks))
    first = max(i for i, (plain, _) in enumerate(starts) if plain <= offset)
    last = max(i for i, (plain, _) in enumerate(starts) if plain < offset + size)
    return {"name": name, "offset": offset, "size": size, "first": first, "last": last,
            "at": starts[first][1], "skip": offset - starts[first][0],
            "bytes": sum(blocks[i][1] for i in range(first, last + 1))}


def carve(chunk, blocks, loc):
    """The inner file itself, out of a dump of its compressed range."""
    plain = bytearray()
    pos = 0
    for i in range(loc["first"], loc["last"] + 1):
        un, pk, flags = blocks[i]
        if pos + pk > len(chunk):
            sys.exit("the dump holds %d of the %d bytes this file needs"
                     % (len(chunk), loc["bytes"]))
        plain += inflate(chunk[pos:pos + pk], un, flags & 0x3f)
        pos += pk
    return bytes(plain[loc["skip"]:loc["skip"] + loc["size"]])


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("head", nargs="?")
    ap.add_argument("tail", nargs="?")
    ap.add_argument("--obb", metavar="FILE",
                    help="read both ends (and carve) out of a whole OBB instead")
    ap.add_argument("--slice", metavar="NAME",
                    help="print the compressed byte range one inner file needs")
    ap.add_argument("--carve", metavar="FILE",
                    help="rebuild that file out of a dump of the range")
    ap.add_argument("--at", type=int,
                    help="where in the bundle FILE begins (default: at the range itself)")
    ap.add_argument("--out", metavar="FILE")
    args = ap.parse_args()

    obb = base = None
    if args.obb:
        head, tail, base, obb = from_obb(args.obb)
    else:
        if not args.head:
            ap.error("pass a head dump, or --obb with the OBB itself")
        with open(args.head, "rb") as f:
            head = f.read()
        tail = None
        if args.tail:
            with open(args.tail, "rb") as f:
                tail = f.read()

    h = header(head)
    print("UnityFS v%d, built by Unity %s (%s)" % (h["version"], h["revision"], h["unity"]))
    print("bundle %d bytes, block table %d -> %d bytes, flags 0x%x (%s%s%s)"
          % (h["size"], h["packed"], h["unpacked"], h["flags"],
             HOW.get(h["flags"] & 0x3f, "?"),
             ", directory" if h["flags"] & 0x40 else "",
             ", table at tail" if h["flags"] & 0x80 else ", table after header"))

    blocks, nodes = table(inflate(blob(h, head, tail), h["unpacked"], h["flags"] & 0x3f))

    if args.slice:
        loc = locate(blocks, nodes, args.slice)
        start = payload(h) + loc["at"]
        print("\n%s: %d B at %d, blocks %d-%d (%d compressed bytes at %d, skip %d)"
              % (loc["name"], loc["size"], loc["offset"], loc["first"], loc["last"],
                 loc["bytes"], start, loc["skip"]))
        if obb:
            # Absolute, because that is the number dd and a file patch actually take.
            print("byte %d of the OBB" % (base + start))
            obb.seek(base + start)
            chunk = obb.read(loc["bytes"])
        elif args.carve:
            with open(args.carve, "rb") as f:
                if args.at is not None:
                    f.seek(start - args.at)
                chunk = f.read(loc["bytes"])
        else:
            print("\n  unzip -p \"$O\" %s | head -c %d | tail -c %d > /sdcard/slice.bin"
                  % (ENTRY, start + loc["bytes"], loc["bytes"]))
            return
        out = args.out or loc["name"]
        with open(out, "wb") as f:
            f.write(carve(chunk, blocks, loc))
        print("\n%s: %d bytes" % (out, os.path.getsize(out)))
        return

    kinds = {}
    for un, pk, flags in blocks:
        key = (un, HOW.get(flags & 0x3f, flags & 0x3f))
        kinds.setdefault(key, [0, 0])
        kinds[key][0] += 1
        kinds[key][1] += pk
    print("\n%d blocks, %.1f MB packed -> %.1f MB plain"
          % (len(blocks), sum(b[1] for b in blocks) / 1e6,
             sum(b[0] for b in blocks) / 1e6))
    for (un, how), (count, pk) in sorted(kinds.items()):
        print("  %5d x %7d B %-6s -> %.1f MB on disk" % (count, un, how, pk / 1e6))

    starts = list(spans(blocks))
    print("\n%d files inside:" % len(nodes))
    for path, offset, size, flags in sorted(nodes, key=lambda n: -n[2]):
        first = last = 0
        for i, (plain, _) in enumerate(starts):
            if plain <= offset:
                first = i
            if plain < offset + size:
                last = i
        cost = sum(blocks[i][1] for i in range(first, last + 1))
        print("  %-46s %9d B at %10d  blocks %d-%d  %.1f MB packed"
              % (path, size, offset, first, last, cost / 1e6))


if __name__ == "__main__":
    main()

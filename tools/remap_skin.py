#!/usr/bin/env python3
"""Points one skin's asset rows at another skin's files, inside the game's own OBB.

Standoff 2 resolves an item id to assets through a `ContentMapping` ScriptableObject
that lives in a `*_definitions.bundle`: `TargetContentIds: ["inventory/44007"]` next
to a list of `{Address, Path, Group}` rows. Rewrite the rows of a skin the account
owns so they read another skin's paths, and the client renders the other skin while
looking up the id it always looked up. Nothing is told about ownership, and nothing
is written into the running process - the edit sits in a file and survives restarts.

Same weapon only. The rows carry textures and materials, never the weapon model, so
an AKR cannot be made to look like a knife here. That trick belongs to the memory
engine, which in turn gives nothing at all inside one gun - the two cover opposite
halves of the problem.

    python tools/remap_skin.py <obb> --list AKR
    python tools/remap_skin.py <obb> --own AKR_2YearsRed --want AKR_Genesis
    python tools/remap_skin.py <obb> --own AKR_2YearsRed --want AKR_Genesis --apply
    python tools/remap_skin.py <obb> --restore
"""
import argparse
import glob
import os
import struct
import sys
import zipfile
import zlib

import UnityPy

SUFFIX = "_definitions.bundle"
TAIL = "_ContentMapping"


def content_mappings(env):
    """Yield (object, typetree) for every ContentMapping in one definitions bundle.

    A MonoBehaviour does not carry its class name - only the MonoScript it points at
    does, so the scripts have to be indexed first. Of the 28 definition classes in
    this bundle only ContentMapping holds asset paths.
    """
    scripts = {}
    for obj in env.objects:
        if obj.type.name == "MonoScript":
            scripts[obj.path_id] = obj.read().m_ClassName
    for obj in env.objects:
        if obj.type.name != "MonoBehaviour":
            continue
        tree = obj.read_typetree()
        if scripts.get(tree["m_Script"]["m_PathID"]) == "ContentMapping":
            yield obj, tree


def rows_of(raw):
    """skin name -> asset rows, for one definitions bundle."""
    out = {}
    for _, tree in content_mappings(UnityPy.load(raw)):
        name = tree["m_Name"]
        if name.endswith(TAIL):
            out[name[: -len(TAIL)]] = tree["Mappings"]
    return out


def index(zf):
    """skin name -> (entry name, rows). The 32 definitions bundles are ~700 KB total.

    Mappings are spread one bundle per DLC group, so the skin being copied from often
    lives in a different bundle than the one being patched - the whole set has to be
    read before either side can be found.
    """
    out = {}
    for info in zf.infolist():
        if not info.filename.endswith(SUFFIX):
            continue
        for name, rows in rows_of(zf.read(info.filename)).items():
            out[name] = (info.filename, rows)
    return out


def build(raw, plan):
    """Give each owned skin in `plan` the row list of the skin it should look like.

    `plan` maps owned skin name -> the wanted skin's rows. Every mapping in the bundle
    is rewritten before the one repack: LZMA-packing a 286 KB bundle once per skin
    would produce nine bundles that cannot all live in the same OBB slot.

    Rows are replaced as a set rather than matched Address by Address, because the two
    skins do not always carry the same slots: FAMAS_BattleSteel has an `M.tga` where
    FAMAS_Protocol has an `MSO.png`, and per-Address copying left the old `M` row
    pointing at BattleSteel's own texture - half of one skin dressed in the other.
    The client looks each row up by its Address, so handing it the other skin's list
    verbatim is both the smaller edit and the honest one.
    """
    env = UnityPy.load(raw)
    done = {}
    for obj, tree in content_mappings(env):
        own = tree["m_Name"]
        if not own.endswith(TAIL):
            continue
        own = own[: -len(TAIL)]
        rows = plan.get(own)
        if rows is None:
            continue
        tree["Mappings"] = rows
        obj.save_typetree(tree)
        done[own] = [row["Address"] for row in rows]
    missing = sorted(set(plan) - set(done))
    if missing:
        sys.exit("no ContentMapping named " + ", ".join(missing))
    # LZMA rather than the LZ4HC the game shipped: the patched bundle has to fit
    # back into the OBB slot it came out of, and LZMA halves it while LZ4 comes
    # out larger than the original and would not fit at all.
    return env.file.save(packer="lzma"), done


def verify(blob, pairs):
    """Read the repacked bundle back and prove every row of every pair moved.

    Repacking a bundle that the game will refuse to load looks exactly like success
    until the phone is in your hand, so the check runs on every build, not on request.
    """
    seen = {}
    for _, tree in content_mappings(UnityPy.load(blob)):
        own = tree["m_Name"]
        if not own.endswith(TAIL):
            continue
        own = own[: -len(TAIL)]
        if own not in pairs:
            continue
        group = pairs[own].lower()
        paths = [row["Path"] for row in tree["Mappings"] if row["Group"] != "ui"]
        assert paths, own + ": no non-ui rows survived the repack"
        assert all(group in p.lower() for p in paths), (own, paths[:2])
        seen[own] = len(paths)
    assert set(seen) == set(pairs), sorted(set(pairs) - set(seen))
    return seen


def slot(path, entry):
    """(payload offset, payload length, local header offset) of one OBB entry.

    Every entry in a Unity OBB is stored, never deflated, so the payload is the bundle
    itself and can be overwritten where it lies - no 1.6 GB rewrite of the archive.
    """
    with zipfile.ZipFile(path) as zf:
        info = zf.getinfo(entry)
    if info.compress_type != zipfile.ZIP_STORED:
        sys.exit(entry + " is deflated, so it cannot be patched in place")
    with open(path, "rb") as f:
        f.seek(info.header_offset + 26)
        name_len, extra_len = struct.unpack("<HH", f.read(4))
    return info.header_offset + 30 + name_len + extra_len, info.file_size, info.header_offset


def central_crc(path, entry):
    """Offset of the entry's CRC32 field in the central directory.

    Zip keeps the checksum twice, and a reader that trusts the copy we forgot would
    reject the archive. The end record is found from the tail because reading 1.6 GB
    to reach the last 22 bytes would be absurd.
    """
    want = entry.encode()
    with open(path, "rb") as f:
        f.seek(0, os.SEEK_END)
        f.seek(max(0, f.tell() - 65557))
        tail = f.read()
        eocd = tail.rindex(b"PK\x05\x06")
        size, start = struct.unpack("<II", tail[eocd + 12:eocd + 20])
        if start == 0xFFFFFFFF:
            sys.exit("zip64 archive - the central directory is not where we look")
        f.seek(start)
        central = f.read(size)
    at = 0
    while at < len(central):
        name_len, extra_len, note_len = struct.unpack("<HHH", central[at + 28:at + 34])
        if central[at + 46:at + 46 + name_len] == want:
            return start + at + 16
        at += 46 + name_len + extra_len + note_len
    sys.exit("entry missing from the central directory: " + entry)


def write_slot(path, entry, blob):
    """Overwrite the entry's payload in place, pad it out, and fix both checksums.

    The slot keeps its original length so every offset in the archive stays valid;
    Unity reads a bundle by the size in its own header, so the zero padding after it
    is never looked at. The bytes that were there are kept next to the OBB, which is
    the only way back short of re-downloading 1.6 GB.
    """
    data_at, length, header_at = slot(path, entry)
    if len(blob) > length:
        sys.exit("patched bundle is %d bytes, slot holds %d" % (len(blob), length))
    payload = blob + b"\x00" * (length - len(blob))
    backup = "%s.%s.orig" % (path, os.path.basename(entry))
    if not os.path.exists(backup):
        with open(path, "rb") as f:
            f.seek(data_at)
            with open(backup, "wb") as out:
                out.write(f.read(length))
    crc = zlib.crc32(payload)
    with open(path, "r+b") as f:
        f.seek(data_at)
        f.write(payload)
        f.seek(header_at + 14)
        f.write(struct.pack("<I", crc))
        f.seek(central_crc(path, entry))
        f.write(struct.pack("<I", crc))
    return backup


def restore(path):
    """Put every backed-up slot back, so a bad guess costs a minute instead of a night."""
    done = 0
    with zipfile.ZipFile(path) as zf:
        names = zf.namelist()
    for backup in glob.glob("%s.*.orig" % path):
        base = os.path.basename(backup)[len(os.path.basename(path)) + 1:-len(".orig")]
        entry = next(n for n in names if n.endswith("/" + base))
        with open(backup, "rb") as f:
            write_slot(path, entry, f.read())
        os.remove(backup)
        print("restored", entry)
        done += 1
    if not done:
        print("nothing to restore")


def read_pairs(args, table):
    """own -> want, from --pairs or a single --own/--want, checked against the table."""
    pairs = {}
    if args.pairs:
        with open(args.pairs, encoding="utf-8") as f:
            for line in f:
                cut = line.split("#")[0].split()
                if cut:
                    pairs[cut[0]] = cut[1]
    elif args.own and args.want:
        pairs[args.own] = args.want
    else:
        sys.exit("need --own and --want, or --pairs FILE (or --list)")
    for own, want in pairs.items():
        for name in (own, want):
            if name not in table:
                sys.exit("unknown skin %s - try --list %s" % (name, name.split("_")[0]))
        if own.split("_")[0] != want.split("_")[0]:
            print("warning: %s and %s are different weapons - the model does not "
                  "follow the textures" % (own, want))
    return pairs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("target", help="the game's OBB, or one *_definitions.bundle out of it")
    ap.add_argument("--list", metavar="PREFIX", help="print skin names starting with PREFIX")
    ap.add_argument("--own", help="skin the account really has, e.g. FAMAS_BattleSteel")
    ap.add_argument("--want", help="skin whose files it should render with")
    ap.add_argument("--pairs", metavar="FILE", help="lines of '<own> <want>', all in one pass")
    ap.add_argument("--apply", action="store_true", help="patch the target in place")
    ap.add_argument("--restore", action="store_true")
    ap.add_argument("--out", help="where to drop the patched bundle instead of --apply")
    args = ap.parse_args()

    if args.restore:
        return restore(args.target)

    # The OBB stays on the phone most of the time, so a definitions bundle pulled out
    # of it is just as valid an input - the patch is the same either way, only the way
    # it is written back differs.
    inside_obb = zipfile.is_zipfile(args.target)
    if inside_obb:
        with zipfile.ZipFile(args.target) as zf:
            table = index(zf)
            if args.list is not None:
                return show(table, args.list)
            pairs = read_pairs(args, table)
            # A batch can straddle bundles - mappings are split one bundle per DLC
            # group - so each bundle that owns any source skin is read and patched
            # on its own.
            raws = {table[own][0]: None for own in pairs}
            for entry in raws:
                raws[entry] = zf.read(entry)
    else:
        raw = open(args.target, "rb").read()
        table = {name: (args.target, rows) for name, rows in rows_of(raw).items()}
        if args.list is not None:
            return show(table, args.list)
        pairs = read_pairs(args, table)
        raws = {args.target: raw}

    by_entry = {}
    for own in pairs:
        by_entry.setdefault(table[own][0], {})[own] = table[pairs[own]][1]

    for entry, plan in by_entry.items():
        blob, done = build(raws[entry], plan)
        rows = verify(blob, {own: pairs[own] for own in plan})
        for own in sorted(plan):
            print("%s -> %s: %d rows (%s), %d verified"
                  % (own, pairs[own], len(done[own]), ", ".join(done[own]), rows[own]))
        if args.apply and inside_obb:
            _, length, _ = slot(args.target, entry)
            print("%s: %d bytes into a %d byte slot" % (entry, len(blob), length))
            print("backup:", write_slot(args.target, entry, blob))
            continue
        out = args.out if args.out and len(by_entry) == 1 else os.path.basename(entry) + ".patched"
        if args.apply and not os.path.exists(entry + ".orig"):
            os.replace(entry, entry + ".orig")
            out = entry
        with open(out, "wb") as f:
            f.write(blob)
        print("wrote %s (%d bytes)" % (out, len(blob)))


def show(table, prefix):
    hits = sorted(n for n in table if n.lower().startswith(prefix.lower()))
    print("\n".join(hits) or "no skin starts with " + prefix)


if __name__ == "__main__":
    main()

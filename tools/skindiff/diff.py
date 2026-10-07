#!/usr/bin/env python3
# Offset-level diff of two skin_probe dumps (default vs skinned).
# Same object, different instance => heap pointers differ every time = noise.
# We flag only 4-byte words that changed AND don't look like a per-instance
# pointer, so the real skin/item-id field stands out.
import struct, sys

def load(p):
    with open(p, "rb") as f:
        return f.read()

def is_ptr_slot(b, off):
    # 8-byte aligned slot whose high dword is a Standoff2 heap tag (0x79..0x7c)
    slot = off & ~7
    if slot + 8 > len(b):
        return False
    hi = struct.unpack_from("<I", b, slot + 4)[0]
    return 0x79 <= hi <= 0x7c

def main(a_path, b_path):
    a, b = load(a_path), load(b_path)
    n = min(len(a), len(b))
    print(f"{a_path} vs {b_path}  ({n} bytes)")
    hits = 0
    for off in range(0, n - 3, 4):
        wa = struct.unpack_from("<I", a, off)[0]
        wb = struct.unpack_from("<I", b, off)[0]
        if wa == wb:
            continue
        if is_ptr_slot(a, off) or is_ptr_slot(b, off):
            continue  # per-instance pointer, ignore
        fa = struct.unpack_from("<f", a, off)[0]
        fb = struct.unpack_from("<f", b, off)[0]
        tag = ""
        if -1e6 < fa < 1e6 and -1e6 < fb < 1e6 and (fa or fb):
            tag = f"  float {fa:.4g} -> {fb:.4g}"
        print(f"+0x{off:03x}: {wa:#010x} ({wa:>10}) -> {wb:#010x} ({wb:>10}){tag}")
        hits += 1
    print(f"-- {hits} non-pointer word change(s)")

if __name__ == "__main__":
    main(*sys.argv[1:3])

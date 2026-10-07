#!/usr/bin/env python3
"""Re-emits one LZ4 block at a byte-exact compressed length.

Repainting a map texture means rewriting LZ4HC blocks inside data.unity3d, and the
bundle stores no block offsets - a block's place on disk is the sum of every
compressed length before it. Change one length and 800 MB has to move. So a new
block is emitted at exactly the length the old one had and the block table is never
touched: the patch stays an in-place overwrite of the same span, which is what
raw_repaint already knows how to push and undo.

The room to do that comes from the data. ASTC barely compresses - a 131072 B block
of it lands at ~126 KB - while the same block filled with void-extent blocks takes
534 B. The slack is spent on literals: every fill byte moved out of the match and
into the literal run costs exactly one byte of output, and that is the dial.

The shape is always the same, because it is the only shape flatten_world and
raw_repaint ever write: original bytes, a span of a repeating 16-byte fill, original
bytes again. One sequence per span - literals up to the first whole fill block, then
an offset-16 match that runs the rest of the span out of itself.

    python tools/lz4_exact.py        # self-check, no OBB needed
"""
import struct
import sys

import lz4.block

PERIOD = 16        # one ASTC block; a void-extent fill repeats at this stride
TAIL = 12          # LZ4 forbids a match ending nearer than this to the block end
MIN_MATCH = 4
WINDOW = 4096      # how far either side of the bisect to hunt for the exact length


def _ext_len(over):
    """Bytes an LZ4 length extension costs for the amount past 15.

    A nibble of 15 always draws at least one extension byte, so 15 itself costs one.
    """
    return over // 255 + 1


def _ext(out, over):
    while over >= 255:
        out.append(255)
        over -= 255
    out.append(over)


def _plan(size, spans, pads, period):
    """(literal start, literal end, match length) per sequence, and where the tail starts.

    A span too short to pay for a match is simply not given one: skipping it leaves the
    cursor where it was, so its bytes are picked up as literals by whichever sequence
    comes next, and the block still decodes to the same thing.
    """
    seqs, cursor, limit = [], 0, size - TAIL
    for (lo, hi), pad in zip(spans, pads):
        seed = lo + period + pad
        stop = min(hi, limit)
        if stop - seed < MIN_MATCH:
            continue
        seqs.append((cursor, seed, stop - seed))
        cursor = stop
    return seqs, cursor


def _size(size, seqs, cursor):
    """What _build would emit, without building it - this is what the search runs on."""
    total = 0
    for start, end, mlen in seqs:
        lit = end - start
        total += 3 + lit
        if lit >= 15:
            total += _ext_len(lit - 15)
        if mlen - MIN_MATCH >= 15:
            total += _ext_len(mlen - MIN_MATCH - 15)
    lit = size - cursor
    total += 1 + lit
    if lit >= 15:
        total += _ext_len(lit - 15)
    return total


def _build(data, seqs, cursor, period):
    out = bytearray()
    for start, end, mlen in seqs:
        lit = end - start
        field = mlen - MIN_MATCH
        out.append((min(lit, 15) << 4) | min(field, 15))
        if lit >= 15:
            _ext(out, lit - 15)
        out += data[start:end]
        out += struct.pack("<H", period)
        if field >= 15:
            _ext(out, field - 15)
    lit = len(data) - cursor
    out.append(min(lit, 15) << 4)
    if lit >= 15:
        _ext(out, lit - 15)
    out += data[cursor:]
    return bytes(out)


def _normalise(spans, size):
    """Sorted, clipped, non-overlapping spans. Overlaps are the caller's bug, not ours.

    Two spans are never merged even when they touch: each carries its own colour, and
    one offset-16 match reaching across the seam would paint the second span with the
    first one's fill.
    """
    out = []
    for lo, hi in sorted(spans):
        lo, hi = max(0, lo), min(size, hi)
        if hi <= lo:
            continue
        if out and lo < out[-1][1]:
            raise ValueError("fill spans overlap at %d" % lo)
        out.append((lo, hi))
    return out


def _spread(pad, caps):
    """Padding poured into the earliest spans that can hold it."""
    pads = []
    for cap in caps:
        take = min(pad, cap)
        pads.append(take)
        pad -= take
    return pads


def encode_exact(data, spans, target, period=PERIOD):
    """LZ4 block bytes that decode to `data` and are exactly `target` bytes long.

    None when the length is out of reach: fill too small to buy the slack, or a target
    so loose that even an all-literal block comes in under it. Both mean the caller
    should leave that block's original bytes alone rather than guess.

    Every returned block is decompressed and compared before it goes back, because the
    failure this guards against is silent - a match one byte off decodes to noise, and
    noise on a wall looks like a working mod until the phone is in your hand.
    """
    size = len(data)
    spans = _normalise(spans, size)
    if not spans:
        return None
    limit = size - TAIL
    caps = [max(0, min(hi, limit) - (lo + period) - MIN_MATCH) for lo, hi in spans]

    def at(pad):
        return _size(size, *_plan(size, spans, _spread(pad, caps), period))

    total = sum(caps)
    if at(0) > target or at(total) < target:
        return None
    lo, hi = 0, total
    while lo < hi:                      # smallest pad whose block is not under target
        mid = (lo + hi) // 2
        if at(mid) < target:
            lo = mid + 1
        else:
            hi = mid
    # The curve steps by one per byte of padding except where a length extension gains
    # or loses a byte, so the exact hit can sit a little either side of the bisect.
    for pad in range(max(0, lo - WINDOW), min(total, lo + WINDOW) + 1):
        if at(pad) != target:
            continue
        out = _build(data, *_plan(size, spans, _spread(pad, caps), period), period)
        assert len(out) == target, (len(out), target)
        assert lz4.block.decompress(out, uncompressed_size=size) == data
        return out
    return None


def _fill(tag):
    """A stand-in for a void-extent block: 16 bytes, and no two tags alike."""
    return bytes((tag, 0xfd)) + b"\xff" * 6 + struct.pack("<4H", tag * 257, 0, 0, 0xffff)


def _case(name, data, spans, target):
    out = encode_exact(bytes(data), spans, target)
    assert out is not None, name + ": no encoding at " + str(target)
    assert len(out) == target, (name, len(out), target)
    assert lz4.block.decompress(out, uncompressed_size=len(data)) == bytes(data), name
    print("  %-28s %6d B -> exactly %6d B" % (name, len(data), target))


def demo():
    """The four shapes a real block comes in, plus the two ways it has to say no.

    Targets here are the real thing: 126369 is what block 1711 of the game's own bundle
    occupies, which is the length any repaint of it has to come back at.
    """
    n, target = 131072, 126369
    rng = __import__("random").Random(7)
    noise = bytes(rng.randrange(256) for _ in range(n))

    _case("whole block", _fill(1) * (n // PERIOD), [(0, n)], target)

    mid = bytearray(noise)
    mid[5008:105008] = _fill(2) * (100000 // PERIOD)
    _case("fill in the middle", mid, [(5008, 105008)], target)

    end = bytearray(noise)
    end[60000:n] = _fill(3) * ((n - 60000) // PERIOD)
    _case("fill to the last byte", end, [(60000, n)], target)

    two = bytearray(noise)
    two[1024:41024] = _fill(4) * (40000 // PERIOD)
    two[41024:81024] = _fill(5) * (40000 // PERIOD)
    # Adjacent, different colours: a tool that merged these would paint the second span
    # with the first one's fill and still report success.
    _case("two colours, no seam", two, [(1024, 41024), (41024, 81024)], target)

    tiny = bytearray(noise)
    tiny[100:116] = _fill(6)
    assert encode_exact(bytes(tiny), [(100, 116)], target) is None, \
        "one ASTC block of fill cannot buy 4 KB of slack"

    assert encode_exact(_fill(7) * (n // PERIOD), [(0, n)], 400) is None, \
        "400 B is under the shortest block this shape can emit"
    assert encode_exact(noise, [], target) is None, "nothing to repaint, nothing to emit"
    print("ok: exact lengths, byte-for-byte roundtrip, and both refusals")


if __name__ == "__main__":
    sys.exit(demo())

#!/usr/bin/env python3
# GaldaChanger host-side engine - patches the game inside BlueStacks from Windows.
#
# Why a Windows process instead of the Android engine: rooting a BlueStacks
# instance is a ban, and its root is a su baked into the image with no Zygisk or
# DenyList to hide behind. HD-Player.exe is an ordinary process owned by the same
# user, and the guest's physical RAM sits inside it as plain PRIVATE+RWX
# allocations - RWX because the ARM translation layer executes out of them. So
# the whole patch happens on this side of the VM boundary and leaves nothing in
# Android for an in-guest check to find: no su, no ADB, no repacked APK.
#
# What this cannot do that engine.cpp can. The Android engine narrows by
# /proc/<pid>/maps - [anon:...] for the managed heap, libil2cpp.so for statics -
# and refuses to write into a file-backed image or a thread stack. There is no
# maps from out here. The guest's RAM is one flat blob of guest-PHYSICAL pages:
#   * region names are gone, and with them --region and the risky-write guard;
#   * a hit's neighbours are only trustworthy inside its own 4 KiB page, because
#     consecutive guest-virtual pages are scattered physical ones.
# An id+count pair is 8 bytes, so the strict match survives every hit except the
# ~0.2% that straddle a page edge. Run clustering does not survive at all, which
# is why --inventory is not ported: name a source skin you own, as always.
#
# Standing in for the lost write guard: more hits than --max-write refuses to
# write anything. Without maps, a wide hit list is the only signal left that the
# pattern is describing a catalog table instead of one inventory row.
#
#   pcengine.py --regions
#   pcengine.py --scan  <findId> [--follow N] [--loose]
#   pcengine.py --write <findId> <writeId> [--follow N] [--offset N]
#   pcengine.py --probe <findId> [--follow N] [--around N]
#   pcengine.py --selftest
import ctypes as C
import ctypes.wintypes as W
import sys

PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
PROCESS_QUERY_INFORMATION, PROCESS_VM_READ = 0x0400, 0x0010
PROCESS_VM_WRITE, PROCESS_VM_OPERATION = 0x0020, 0x0008
MEM_COMMIT, MEM_PRIVATE = 0x1000, 0x20000
WRITABLE = (0x04, 0x40)  # PAGE_READWRITE, PAGE_EXECUTE_READWRITE

CHUNK = 4 << 20
PAGE = 4096
# Same reasoning as engine.cpp: a pass writing more addresses than this is
# corrupting the client, not changing a skin.
MAX_HITS = 4096
# Guest RAM is gibibytes; nothing smaller than this is it.
MIN_REGION = 256 << 20


# --- pure logic, same shape as engine.cpp's matchChunk ------------------------

def needle(find_id, follow=None):
    """Bytes to search for. With follow, id and the dword after it must both
    match - that is the whole narrowing the host side still gets."""
    n = int(find_id).to_bytes(4, "little", signed=False)
    if follow is not None:
        n += int(follow).to_bytes(4, "little", signed=False)
    return n


def find_aligned(buf, pat, base=0, align=4):
    """Every 4-aligned occurrence of pat in buf, as absolute addresses. Uses
    bytes.find so the scan runs at memmem speed, not Python speed."""
    out, pos = [], 0
    while True:
        pos = buf.find(pat, pos)
        if pos < 0:
            return out
        if (base + pos) % align == 0:
            out.append(base + pos)
        pos += 1


def straddles_page(addr, size):
    """True when the match crosses a guest-physical page edge, where the bytes
    after the boundary belong to some unrelated guest page."""
    return addr // PAGE != (addr + size - 1) // PAGE


def step_and_overlap(pat_len):
    """Chunk stride that cannot drop a match sitting on a chunk seam, keeping
    both ends 4-aligned."""
    over = (pat_len - 4 + 3) // 4 * 4 if pat_len > 4 else 0
    return CHUNK - over, over


# --- Windows layer, replacing /proc/<pid>/{mem,maps} --------------------------

class MBI(C.Structure):
    _fields_ = [("BaseAddress", C.c_ulonglong), ("AllocationBase", C.c_ulonglong),
                ("AllocationProtect", W.DWORD), ("__a1", W.DWORD),
                ("RegionSize", C.c_ulonglong), ("State", W.DWORD),
                ("Protect", W.DWORD), ("Type", W.DWORD), ("__a2", W.DWORD)]


k32 = C.WinDLL("kernel32", use_last_error=True)
k32.OpenProcess.restype = W.HANDLE
k32.VirtualQueryEx.restype = C.c_size_t
k32.QueryFullProcessImageNameW.restype = W.BOOL
# nSize is SIZE_T; without argtypes ctypes would pass it as a 32-bit int and
# leave the top half of the register to chance.
k32.ReadProcessMemory.argtypes = [W.HANDLE, C.c_void_p, C.c_void_p,
                                  C.c_size_t, C.POINTER(C.c_size_t)]
k32.WriteProcessMemory.argtypes = k32.ReadProcessMemory.argtypes


def find_pid(exe="HD-Player.exe"):
    """BlueStacks gets a new pid every restart, so this is resolved per run and
    never cached."""
    psapi = C.WinDLL("psapi")
    pids = (W.DWORD * 8192)()
    got = W.DWORD()
    if not psapi.EnumProcesses(C.byref(pids), C.sizeof(pids), C.byref(got)):
        return None
    buf, size = C.create_unicode_buffer(1024), W.DWORD(1024)
    for pid in pids[:got.value // C.sizeof(W.DWORD)]:
        h = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
        if not h:
            continue
        size.value = 1024
        ok = k32.QueryFullProcessImageNameW(h, 0, buf, C.byref(size))
        k32.CloseHandle(h)
        if ok and buf.value.lower().endswith(exe.lower()):
            return pid
    return None


def guest_regions(h, min_size=MIN_REGION):
    """The stand-in for maps: committed private writable allocations big enough
    to be the guest's physical RAM. This is as much classification as the host
    side can do - no names, no file backing, no idea which page is a heap."""
    out, addr, mbi = [], 0, MBI()
    while addr < (1 << 47):
        if k32.VirtualQueryEx(h, C.c_void_p(addr), C.byref(mbi), C.sizeof(mbi)) == 0:
            break
        if (mbi.State == MEM_COMMIT and mbi.Type == MEM_PRIVATE
                and mbi.Protect in WRITABLE and mbi.RegionSize >= min_size):
            out.append((mbi.BaseAddress, mbi.RegionSize, mbi.Protect))
        nxt = mbi.BaseAddress + mbi.RegionSize
        if nxt <= addr:
            break
        addr = nxt
    return out


def read_at(h, addr, size):
    """Whole-chunk read, falling back to page-wise on failure the way
    engine.cpp's readAvailable does - a region can shrink mid-scan."""
    buf, got = (C.c_char * size)(), C.c_size_t()
    if k32.ReadProcessMemory(h, C.c_void_p(addr), buf, size, C.byref(got)):
        return bytes(buf[:got.value])
    parts = bytearray()
    for off in range(0, size, PAGE):
        n = min(PAGE, size - off)
        pg = (C.c_char * n)()
        if k32.ReadProcessMemory(h, C.c_void_p(addr + off), pg, n, C.byref(got)):
            parts += bytes(pg[:got.value])
            if got.value < n:
                break
        else:
            break  # a hole ends the chunk; the next chunk picks up after it
    return bytes(parts)


def write_at(h, addr, data):
    got = C.c_size_t()
    ok = k32.WriteProcessMemory(h, C.c_void_p(addr), data, len(data), C.byref(got))
    return bool(ok) and got.value == len(data)


# --- sweep --------------------------------------------------------------------

def sweep(h, regions, pat, keep_straddling=False):
    hits, scanned = [], 0
    step, over = step_and_overlap(len(pat))
    for base, size, _prot in regions:
        off = 0
        while off < size:
            want = min(CHUNK, size - off)
            buf = read_at(h, base + off, want)
            if not buf:
                off += want
                continue
            scanned += len(buf)
            for a in find_aligned(buf, pat, base + off):
                # Past a page edge the following dword is a different guest
                # page, so a strict match there proved nothing.
                if len(pat) > 4 and straddles_page(a, len(pat)) and not keep_straddling:
                    continue
                hits.append(a)
                if len(hits) > MAX_HITS:
                    return hits, scanned
            if len(buf) == want:
                # Full chunk: step back by the overlap so a match lying on the
                # seam is still whole in the next buffer.
                off += step if want == CHUNK else want
            else:
                off += max(len(buf), PAGE)  # short read, just keep moving
    return hits, scanned


def open_guest(need_write=False):
    pid = find_pid()
    if pid is None:
        sys.exit("HD-Player.exe не найден — BlueStacks запущен?")
    rights = PROCESS_QUERY_INFORMATION | PROCESS_VM_READ
    if need_write:
        rights |= PROCESS_VM_WRITE | PROCESS_VM_OPERATION
    h = k32.OpenProcess(rights, False, pid)
    if not h:
        sys.exit(f"OpenProcess({pid}) не удался, err={C.get_last_error()}")
    regions = guest_regions(h)
    if not regions:
        sys.exit("окно гостевой RAM не найдено — инстанс ещё грузится?")
    return pid, h, regions


# --- modes --------------------------------------------------------------------

def mode_regions():
    pid, h, regions = open_guest()
    total = sum(sz for _b, sz, _p in regions)
    print(f"HD-Player.exe pid {pid}, окно гостевой RAM: "
          f"{total / (1 << 30):.2f} ГиБ в {len(regions)} регионах\n")
    print(f"{'база':>16}  {'размер':>12}  protect")
    for base, size, prot in sorted(regions, key=lambda r: -r[1]):
        tag = " RWX" if prot == 0x40 else ""
        print(f"{base:>16x}  {size / (1 << 20):>9.0f} МиБ  {hex(prot)}{tag}")
    k32.CloseHandle(h)


def report(hits, scanned, pat):
    print(f"просканировано {scanned / (1 << 30):.2f} ГиБ, "
          f"шаблон {pat.hex()}, попаданий {len(hits)}"
          f"{' (обрезано)' if len(hits) > MAX_HITS else ''}")
    for a in hits[:40]:
        print(f"  {a:x}")
    if len(hits) > 40:
        print(f"  ... и ещё {len(hits) - 40}")


def mode_scan(find_id, follow, loose):
    _pid, h, regions = open_guest()
    pat = needle(find_id, follow)
    hits, scanned = sweep(h, regions, pat, keep_straddling=loose)
    report(hits, scanned, pat)
    if follow is None and len(hits) > 64:
        print("\nбез --follow это просто все вхождения числа. Дай count "
              "предмета (обычно 1) через --follow, чтобы сузить.")
    k32.CloseHandle(h)


def mode_probe(find_id, follow, around, loose):
    _pid, h, regions = open_guest()
    pat = needle(find_id, follow)
    hits, scanned = sweep(h, regions, pat, keep_straddling=loose)
    report(hits, scanned, pat)
    for a in hits[:8]:
        lo = max(a - around, a // PAGE * PAGE)  # никогда не выходим за свою страницу
        hi = min(a + around + 4, (a // PAGE + 1) * PAGE)
        buf = read_at(h, lo, hi - lo)
        print(f"\n{a:x}  (страница {a // PAGE * PAGE:x})")
        for off in range(0, len(buf) - 3, 4):
            addr = lo + off
            val = int.from_bytes(buf[off:off + 4], "little")
            mark = "  <<<" if addr == a else ""
            print(f"  {addr:x}  {addr - a:+5d}  {val:>11d}  {val:08x}{mark}")
    k32.CloseHandle(h)


def mode_write(find_id, new_id, follow, offset, max_write, loose):
    _pid, h, regions = open_guest(need_write=True)
    pat = needle(find_id, follow)
    hits, scanned = sweep(h, regions, pat, keep_straddling=loose)
    report(hits, scanned, pat)
    if not hits:
        sys.exit("\nнечего писать — предмет не найден. Игра в меню инвентаря?")
    # Без maps единственный оставшийся признак того, что шаблон описывает
    # таблицу каталога, а не одну строку инвентаря, — широкий список попаданий.
    if len(hits) > max_write:
        sys.exit(f"\nотказ: {len(hits)} адресов > --max-write {max_write}. "
                 "Похоже на таблицу каталога, а не на твой предмет. "
                 "Сузь через --follow или подними лимит осознанно.")
    val = int(new_id).to_bytes(4, "little", signed=False)
    print()
    for a in hits:
        at = a + offset
        ok = write_at(h, at, val)
        back = read_at(h, at, 4)
        got = int.from_bytes(back, "little") if len(back) == 4 else None
        print(f"  {at:x}  {'ok' if ok else 'ОШИБКА'}  читается обратно: {got}")
    print("\nОдин выстрел, без удержания и без восстановления: держать значение "
          "— это краш на загрузке матча. Открой инвентарь и посмотри.")
    k32.CloseHandle(h)


def selftest():
    assert needle(1) == b"\x01\x00\x00\x00"
    assert needle(0x11223344, 1) == b"\x44\x33\x22\x11\x01\x00\x00\x00"

    # выровненное попадание находится, невыровненное — нет
    buf = b"\x00" * 8 + needle(5, 1) + b"\x00" * 8
    assert find_aligned(buf, needle(5, 1), 0) == [8]
    assert find_aligned(b"\x00" + needle(5, 1), needle(5, 1), 0) == []

    # склейка чанков: перекрытие должно быть >= хвоста шаблона и кратно 4
    step, over = step_and_overlap(8)
    assert over == 4 and step == CHUNK - 4
    assert step_and_overlap(4) == (CHUNK, 0)

    # пара id+count через границу страницы недоказуема
    assert straddles_page(PAGE - 4, 8)
    assert not straddles_page(PAGE - 8, 8)
    assert not straddles_page(PAGE - 4, 4)

    # доля попаданий, которые теряются на границах: ровно один слот из 1024
    lost = sum(straddles_page(a, 8) for a in range(0, PAGE, 4))
    assert lost == 1, lost
    print(f"ок. потери на границах страниц: {lost}/{PAGE // 4} "
          f"= {100 * lost / (PAGE // 4):.2f}% попаданий")


def main():
    import argparse
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--regions", action="store_true", help="показать окно гостевой RAM")
    p.add_argument("--scan", type=int, metavar="ID", help="найти id предмета")
    p.add_argument("--write", type=int, nargs=2, metavar=("ID", "НОВЫЙ"))
    p.add_argument("--probe", type=int, metavar="ID", help="дампить окружение попаданий")
    p.add_argument("--selftest", action="store_true")
    p.add_argument("--follow", type=int, help="dword сразу после id (count, обычно 1)")
    p.add_argument("--offset", type=int, default=0, help="писать по адрес+смещение")
    p.add_argument("--around", type=int, default=32)
    p.add_argument("--max-write", type=int, default=64,
                   help="больше этого числа адресов — не писать вообще")
    p.add_argument("--loose", action="store_true",
                   help="не выбрасывать попадания через границу страницы")
    a = p.parse_args()

    if a.selftest:
        selftest()
    elif a.regions:
        mode_regions()
    elif a.scan is not None:
        mode_scan(a.scan, a.follow, a.loose)
    elif a.probe is not None:
        mode_probe(a.probe, a.follow, a.around, a.loose)
    elif a.write:
        mode_write(a.write[0], a.write[1], a.follow, a.offset, a.max_write, a.loose)
    else:
        p.print_help()


if __name__ == "__main__":
    main()

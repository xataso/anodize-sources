"""Verify the packaged ARM64 payload remains compatible with its manual loader.

python tools/test_payload.py "anodize v1.apk"
"""
import struct
import sys
import zipfile


with zipfile.ZipFile(sys.argv[1]) as apk:
    assert apk.testzip() is None
    payload = apk.read("lib/arm64-v8a/libviewmodel.so")
    worker = apk.read("lib/arm64-v8a/libesp.so")
    dex = b"".join(apk.read(n) for n in apk.namelist() if n.endswith(".dex"))
    glow = apk.read("assets/anodize_glow.bundle")
    skin_launcher = apk.read("assets/client_skins.sh")
assert glow.startswith(b"UnityFS\0") and len(glow) < 100000
assert payload[:6] == b"\x7fELF\x02\x01", "Expected little-endian ELF64"
assert struct.unpack_from("<H", payload, 18)[0] == 183, "Expected ARM64"
offset = struct.unpack_from("<Q", payload, 40)[0]
stride, count = struct.unpack_from("<HH", payload, 58)
sections = [struct.unpack_from("<IIQQQQIIQQ", payload, offset + i * stride)
            for i in range(count)]
imports = set()
for section in sections:
    if section[1] != 11:  # SHT_DYNSYM
        continue
    strings = sections[section[6]]
    table = payload[strings[4]:strings[4] + strings[5]]
    for at in range(section[4], section[4] + section[5], section[9]):
        name, _, _, index, _, _ = struct.unpack_from("<IBBHQQ", payload, at)
        if index == 0 and name:
            imports.add(table[name:table.index(b"\0", name)].decode())
assert imports, "Missing dynamic symbol table"
ifuncs = {"memcpy", "memmove", "memset", "memchr", "memcmp", "strlen", "strcmp", "strncmp", "strchr", "strrchr"}
assert not imports & ifuncs, f"Unsupported bionic IFUNC imports: {imports & ifuncs}"
assert b"visuals9" in payload and b"visuals9" in dex, "Payload/launcher version mismatch"
assert b"clientskins3" in payload and b"VERSION=clientskins3" in skin_launcher, "Skin protocol mismatch"
assert b"ESP: stream visuals9" in worker, "Missing current external ESP worker"
print("Packaged payload checks passed: ARM64, imports, version, ZIP integrity")

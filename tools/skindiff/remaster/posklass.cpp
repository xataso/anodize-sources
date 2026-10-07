// Standoff2 remaster: enumerate every live instance of a position-bearing klass
// (authorized, own device). posdiff proved klass 0x70421a78f0 carries a walk-verified
// world Vec3 at +0x14. Here: find ALL instances (8-aligned word == klass), read the
// position, and probe each object's own bytes for an embedded NetObjectId (uint id,
// byte owner<64, byte type, ushort inst) so we learn if it's per-player and get the
// owner/team byte -> the ESP anchor. Also dumps slots of the first few.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ posklass.cpp -o posklass
// Run:   posklass <klassHex> [posOff=0x14]     (stand in a live round)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

using addr_t = uintptr_t;
using ull = unsigned long long;
static int mem_fd = -1;
static bool in_band(addr_t v) { return v >= 0x7000000000ULL && v < 0x7100000000ULL; }

static pid_t find_pid(const char* pkg) {
    DIR* d = opendir("/proc"); if (!d) return -1; pid_t f = -1;
    while (dirent* e = readdir(d)) {
        char* z; long v = strtol(e->d_name, &z, 10); if (z == e->d_name || *z) continue;
        char p[64], n[256] = {}; snprintf(p, sizeof p, "/proc/%ld/cmdline", v);
        int fd = open(p, O_RDONLY); if (fd < 0) continue;
        ssize_t k = read(fd, n, sizeof n - 1); close(fd);
        if (k > 0 && !strcmp(n, pkg)) { f = (pid_t)v; break; }
    }
    closedir(d); return f;
}

struct RB { addr_t s, e; std::vector<uint8_t> b; };
static std::vector<RB> mem;
static const uint8_t* pat(addr_t a, size_t n) {
    int lo = 0, hi = (int)mem.size() - 1;
    while (lo <= hi) { int m = (lo + hi) / 2;
        if (a < mem[m].s) hi = m - 1;
        else if (a >= mem[m].e) lo = m + 1;
        else { if (a + n > mem[m].e) return nullptr; return mem[m].b.data() + (a - mem[m].s); } }
    return nullptr;
}
static bool R(addr_t a, addr_t& o) { auto p = pat(a, 8); if (!p) return false; memcpy(&o, p, 8); return true; }
static bool RN(addr_t a, void* d, size_t n) { auto p = pat(a, n); if (!p) return false; memcpy(d, p, n); return true; }

int main(int argc, char** argv) {
    if (argc < 2) { puts("usage: posklass <klassHex> [posOff=0x14]"); return 1; }
    addr_t KLASS = strtoull(argv[1], nullptr, 16);
    int poff = argc > 2 ? (int)strtol(argv[2], nullptr, 16) : 0x14;
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
    FILE* f = fopen(mp, "r"); char line[768];
    while (f && fgets(line, sizeof line, f)) {
        unsigned long s = 0, e = 0; char perms[8] = {};
        if (sscanf(line, "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (perms[0] != 'r' || perms[1] != 'w' || strchr(line, '/')) continue;
        if (s < 0x7000000000ULL || s >= 0x7100000000ULL) continue;
        if (e - s < 0x1000 || e - s > (300ull << 20)) continue;
        RB r; r.s = s; r.e = e; r.b.resize(e - s);
        if (pread(mem_fd, r.b.data(), e - s, (off_t)s) == (ssize_t)(e - s)) mem.push_back(std::move(r));
    }
    if (f) fclose(f);
    std::sort(mem.begin(), mem.end(), [](const RB& a, const RB& b) { return a.s < b.s; });
    printf("pid=%d klass=0x%llx posOff=0x%x\n", pid, (ull)KLASS, poff);

    std::vector<addr_t> inst;
    for (auto& r : mem)
        for (size_t i = 0; i + 8 <= r.b.size(); i += 8) {
            addr_t v; memcpy(&v, r.b.data() + i, 8);
            if (v == KLASS) inst.push_back(r.s + i);
        }
    printf("=== %zu instance(s) ===\n", inst.size());
    int shown = 0;
    for (addr_t o : inst) {
        float x, y, z; if (!RN(o + poff, &x, 4) || !RN(o + poff + 4, &y, 4) || !RN(o + poff + 8, &z, 4)) continue;
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) continue;
        // probe for an embedded NetObjectId
        char nid[96] = "-";
        for (int off = 0x08; off <= 0x40; off += 4) {
            uint64_t V; if (!RN(o + off, &V, 8)) break;
            uint32_t id = (uint32_t)V; uint8_t ow = (V >> 32) & 0xff, ty = (V >> 40) & 0xff; uint16_t in = (V >> 48) & 0xffff;
            if (id == 0 || id >= 0x08000000 || ow > 63 || ty < 1 || ty > 64 || in == 0) continue;
            snprintf(nid, sizeof nid, "noid@0x%x id=%u ow=%u ty=%u inst=%u", off, id, ow, ty, in); break;
        }
        int i10; RN(o + 0x10, &i10, 4);
        printf("obj=0x%llx  pos(%.2f,%.2f,%.2f)  +0x10=%d  %s\n", (ull)o, x, y, z, i10, nid);
        if (++shown >= 80) { puts("...(cap 80)"); break; }
    }
    return 0;
}

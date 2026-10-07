// Standoff2 remaster: NetObjectId hunter (authorized, own device). No layout guess
// about arrays -- scans every heap OBJECT (in-band klass ptr whose [klass] is in-band)
// and probes a small window of field offsets for an embedded NetObjectId:
//   uint id@+0 !=0, byte OwnerId@+4 (0..63), byte TypeId@+5 (1..64), ushort Inst@+6 !=0.
// Tallies by (klass, offset); the bucket with ~playercount hits, several distinct
// owners and one/few types == krm and its true NetObjectId offset. This self-validates
// the krm klass + offset live, without trusting the array/szarray shape.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ noid_scan.cpp -o noid_scan
// Run:   noid_scan            (stand in a live round)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <unordered_map>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

using addr_t = uintptr_t;
using ull = unsigned long long;
static int mem_fd = -1;
static addr_t g_lo = 0x7000000000ULL, g_hi = 0x8000000000ULL;   // dynamic; ASLR relocates the managed heap each launch
static bool in_band(addr_t v) { return v >= g_lo && v < g_hi; }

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
static bool R(addr_t a, addr_t& o) {
    int lo = 0, hi = (int)mem.size() - 1;
    while (lo <= hi) { int m = (lo + hi) / 2;
        if (a < mem[m].s) hi = m - 1;
        else if (a >= mem[m].e) lo = m + 1;
        else { if (a + 8 > mem[m].e) return false; memcpy(&o, mem[m].b.data() + (a - mem[m].s), 8); return true; } }
    return false;
}

struct Bkt { int count = 0; uint64_t owners = 0; uint64_t types = 0; addr_t eg = 0; };

int main() {
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
    FILE* f = fopen(mp, "r"); char line[768]; addr_t lo = ~0ULL, hi = 0;
    while (f && fgets(line, sizeof line, f)) {
        unsigned long s = 0, e = 0; char perms[8] = {};
        if (sscanf(line, "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (perms[0] != 'r' || perms[1] != 'w' || strchr(line, '/') || strchr(line, '[')) continue;
        if (s < 0x7000000000ULL || s >= 0x8000000000ULL) continue;
        if (e - s < 0x1000 || e - s > (300ull << 20)) continue;
        RB r; r.s = s; r.e = e; r.b.resize(e - s);
        if (pread(mem_fd, r.b.data(), e - s, (off_t)s) == (ssize_t)(e - s)) { if (s < lo) lo = s; if (e > hi) hi = e; mem.push_back(std::move(r)); }
    }
    if (f) fclose(f);
    if (!mem.empty()) { g_lo = lo; g_hi = hi; }
    std::sort(mem.begin(), mem.end(), [](const RB& a, const RB& b) { return a.s < b.s; });
    size_t total = 0; for (auto& r : mem) total += r.e - r.s;
    printf("pid=%d heap=%zu regions (%.0f MB) scanning NetObjectId windows...\n", pid, mem.size(), total / 1048576.0);

    std::unordered_map<uint64_t, Bkt> tally;                  // key = (klass<<8)|offset
    for (auto& r : mem)
        for (size_t i = 0; i + 0x48 <= r.b.size(); i += 8) {
            addr_t K; memcpy(&K, r.b.data() + i, 8);
            if (!in_band(K)) continue;
            addr_t kk; if (!R(K, kk) || !in_band(kk)) continue;   // K looks like a klass
            for (int off = 0x08; off <= 0x40; off += 4) {
                uint64_t V; memcpy(&V, r.b.data() + i + off, 8);
                uint32_t id = (uint32_t)V; uint8_t ow = (V >> 32) & 0xff, ty = (V >> 40) & 0xff;
                uint16_t inst = (V >> 48) & 0xffff;
                if (id == 0 || id >= 0x08000000) continue;
                if (ow > 63) continue;
                if (ty < 1 || ty > 64) continue;
                if (inst == 0) continue;
                auto& t = tally[((uint64_t)K << 8) | (uint32_t)off];
                if (!t.count) t.eg = r.s + i;
                t.count++; t.owners |= (1ull << ow); t.types |= (1ull << (ty & 63));
            }
        }
    std::vector<std::pair<uint64_t, Bkt>> v(tally.begin(), tally.end());
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) {
        int da = __builtin_popcountll(a.second.owners), db = __builtin_popcountll(b.second.owners);
        return da != db ? da > db : a.second.count > b.second.count; });
    printf("=== %zu (klass,offset) buckets; top by distinct owners ===\n", v.size());
    int shown = 0;
    for (auto& e : v) {
        addr_t K = e.first >> 8; int off = e.first & 0xff;
        printf("klass=0x%llx off=0x%02x count=%d distinctOwners=%d distinctTypes=%d eg=0x%llx\n",
               (ull)K, off, e.second.count, __builtin_popcountll(e.second.owners),
               __builtin_popcountll(e.second.types), (ull)e.second.eg);
        if (++shown >= 40) break;
    }
    return 0;
}

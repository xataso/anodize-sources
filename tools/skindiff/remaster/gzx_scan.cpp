// Standoff2 remaster: locate gzx registry by collection-shape (authorized, own device).
// gzx (arm64) = heap object with, at fixed offsets: +0x10 Dictionary, +0x18 yjk
// (holder of the krm[] entity szarray), +0x28 Dictionary. A Dictionary is recognizable
// (buckets int[] @+0x10, entries Entry[] @+0x18, count @+0x20 <= entries.len); the yjk
// array is uniform-klass (all net-objects are one klass krm). Two dicts + a uniform
// small array hanging off one object is highly specific. On a hit we DUMP array[0]
// (annotated slots) to read krm's real layout live -> NetObjectId + component ptrs.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ gzx_scan.cpp -o gzx_scan
// Run:   gzx_scan            (stand in a live round)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
static bool R(addr_t a, addr_t& o) {
    int lo = 0, hi = (int)mem.size() - 1;
    while (lo <= hi) { int m = (lo + hi) / 2;
        if (a < mem[m].s) hi = m - 1;
        else if (a >= mem[m].e) lo = m + 1;
        else { if (a + 8 > mem[m].e) return false; memcpy(&o, mem[m].b.data() + (a - mem[m].s), 8); return true; } }
    return false;
}
static bool szarray(addr_t a, uint32_t& len) {               // a = array object header
    addr_t k, bnd, l;
    if (!R(a, k) || !in_band(k)) return false;
    if (!R(a + 0x10, bnd) || bnd != 0) return false;          // szarray: null bounds
    if (!R(a + 0x18, l)) return false; len = (uint32_t)l; return true;
}
static bool is_dict(addr_t d) {
    if (!in_band(d)) return false;
    addr_t b, en; if (!R(d + 0x10, b) || !R(d + 0x18, en)) return false;
    uint32_t bl, el; if (!szarray(b, bl) || bl < 1 || bl > 200000) return false;
    if (!szarray(en, el) || el < 1 || el > 200000) return false;
    addr_t cnt; if (!R(d + 0x20, cnt)) return false;
    return (uint32_t)cnt <= el;
}
static void slots(addr_t o, int n) {                          // annotate object slots 0..8n
    for (int k = 0; k < n; k++) {
        addr_t v; if (!R(o + 8 * k, v)) { printf("   +0x%02x  ??\n", k * 8); continue; }
        addr_t vk;
        if (in_band(v) && R(v, vk) && in_band(vk))
            printf("   +0x%02x  0x%llx  -> klass 0x%llx\n", k * 8, (ull)v, (ull)vk);
        else {
            uint8_t bts[8]; memcpy(bts, &v, 8);
            float f0, f1; memcpy(&f0, bts, 4); memcpy(&f1, bts + 4, 4);
            printf("   +0x%02x  0x%llx  i32=%d,%d  f=%.3f,%.3f  b=%u,%u,%u,%u,%u,%u,%u,%u\n",
                   k * 8, (ull)v, (int)(uint32_t)v, (int)(v >> 32), f0, f1,
                   bts[0], bts[1], bts[2], bts[3], bts[4], bts[5], bts[6], bts[7]);
        }
    }
}

struct Cand { addr_t O, d1, d2, arr, ke; uint32_t alen, ycnt; };
int main() {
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
    size_t total = 0; for (auto& r : mem) total += r.e - r.s;
    printf("pid=%d heap=%zu regions (%.0f MB)\n", pid, mem.size(), total / 1048576.0);

    std::vector<Cand> cands;
    for (auto& r : mem)
        for (size_t i = 0; i + 0x40 <= r.b.size(); i += 8) {
            addr_t K; memcpy(&K, r.b.data() + i, 8); if (!in_band(K)) continue;
            addr_t kk; if (!R(K, kk) || !in_band(kk)) continue;
            addr_t O = r.s + i, d1, y, d2;
            memcpy(&d1, r.b.data() + i + 0x10, 8);
            memcpy(&y,  r.b.data() + i + 0x18, 8);
            memcpy(&d2, r.b.data() + i + 0x28, 8);
            if (!in_band(d1) || !in_band(y) || !in_band(d2)) continue;
            if (!is_dict(d1) || !is_dict(d2)) continue;
            addr_t arr; if (!R(y + 0x10, arr) || !in_band(arr)) continue;
            uint32_t alen; if (!szarray(arr, alen) || alen < 1 || alen > 256) continue;
            addr_t yc; R(y + 0x18, yc); uint32_t ycnt = (uint32_t)yc;
            if (ycnt < 1 || ycnt > alen) continue;
            addr_t Ke = 0; bool uni = true; uint32_t n = alen < 32 ? alen : 32;
            for (uint32_t j = 0; j < n; j++) {
                addr_t e, ek; if (!R(arr + 0x20 + 8 * j, e) || !in_band(e)) { uni = false; break; }
                if (!R(e, ek) || !in_band(ek)) { uni = false; break; }
                if (j == 0) Ke = ek; else if (ek != Ke) { uni = false; break; }
            }
            if (uni) cands.push_back({O, d1, d2, arr, Ke, alen, ycnt});
        }
    printf("=== %zu gzx candidate(s) ===\n", cands.size());
    int shown = 0;
    for (auto& c : cands) {
        printf("\ngzx?=0x%llx  dict@+0x10=0x%llx dict@+0x28=0x%llx  yjk.arr=0x%llx elemKlass=0x%llx len=%u count=%u\n",
               (ull)c.O, (ull)c.d1, (ull)c.d2, (ull)c.arr, (ull)c.ke, c.alen, c.ycnt);
        if (++shown >= 12) break;
    }
    if (!cands.empty()) {
        addr_t e0 = 0; R(cands[0].arr + 0x20, e0);
        printf("\n== entity[0] = 0x%llx (klass 0x%llx) slot dump ==\n", (ull)e0, (ull)cands[0].ke);
        if (in_band(e0)) slots(e0, 14);
    }
    return 0;
}

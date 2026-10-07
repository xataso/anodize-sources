// Standoff2 remaster: empirical player-entity finder (authorized, own device).
// Trusts NO dump offset. Scans every heap object, tallies by klass. For each klass
// with a player-like instance count (2..40), probes every field offset for a Vector3
// that is (a) finite & plausible world-scale on every instance and (b) DIFFERS across
// instances (players stand apart). A klass whose instances each carry a live, varying
// Vec3 == the position component (sgg) or the entity holding it -> our ESP anchor,
// and the offset is measured live, not recomputed. Dumps the winners with per-instance xyz.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ player_find.cpp -o player_find
// Run:   player_find            (stand in a live round)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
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
static const uint8_t* ptr_at(addr_t a, size_t n) {           // pointer into preloaded heap or null
    int lo = 0, hi = (int)mem.size() - 1;
    while (lo <= hi) { int m = (lo + hi) / 2;
        if (a < mem[m].s) hi = m - 1;
        else if (a >= mem[m].e) lo = m + 1;
        else { if (a + n > mem[m].e) return nullptr; return mem[m].b.data() + (a - mem[m].s); } }
    return nullptr;
}
static bool R(addr_t a, addr_t& o) { auto p = ptr_at(a, 8); if (!p) return false; memcpy(&o, p, 8); return true; }
static bool vec3(addr_t a, float& x, float& y, float& z) {
    auto p = ptr_at(a, 12); if (!p) return false;
    memcpy(&x, p, 4); memcpy(&y, p + 4, 4); memcpy(&z, p + 8, 4); return true;
}
static bool vok(float x, float y, float z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    float m = x * x + y * y + z * z; return m >= 0.25f && m <= 1e10f;
}

struct KI { int count = 0; addr_t eg[4] = {}; };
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
    printf("pid=%d heap=%zu regions (%.0f MB)\n", pid, mem.size(), total / 1048576.0);

    std::unordered_map<addr_t, KI> t;
    for (auto& r : mem)
        for (size_t i = 0; i + 0x10 <= r.b.size(); i += 8) {
            addr_t K; memcpy(&K, r.b.data() + i, 8); if (!in_band(K)) continue;
            addr_t kk; if (!R(K, kk) || !in_band(kk)) continue;
            auto& ki = t[K]; if (ki.count < 4) ki.eg[ki.count] = r.s + i; ki.count++;
        }
    printf("=== %zu klasses; probing count 2..40 for a live varying Vec3 ===\n", t.size());

    struct Hit { addr_t k; int off, count; float v[4][3]; int ni; };
    std::vector<Hit> hits;
    for (auto& kv : t) {
        int c = kv.second.count; if (c < 2 || c > 40) continue;
        int ni = c < 4 ? c : 4;
        for (int off = 0x10; off <= 0x120; off += 4) {
            float vv[4][3]; bool ok = true;
            for (int j = 0; j < ni; j++) {
                if (!vec3(kv.second.eg[j] + off, vv[j][0], vv[j][1], vv[j][2]) ||
                    !vok(vv[j][0], vv[j][1], vv[j][2])) { ok = false; break; }
            }
            if (!ok) continue;
            bool varies = false;
            for (int j = 1; j < ni; j++)
                if (fabsf(vv[j][0] - vv[0][0]) + fabsf(vv[j][1] - vv[0][1]) + fabsf(vv[j][2] - vv[0][2]) > 0.5f)
                    varies = true;
            if (!varies) continue;
            Hit h; h.k = kv.first; h.off = off; h.count = c; h.ni = ni;
            memcpy(h.v, vv, sizeof vv); hits.push_back(h);
        }
    }
    std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.count > b.count; });
    printf("=== %zu (klass,off) with varying Vec3 ===\n", hits.size());
    int shown = 0;
    for (auto& h : hits) {
        printf("klass=0x%llx off=0x%02x count=%d\n", (ull)h.k, h.off, h.count);
        for (int j = 0; j < h.ni; j++) printf("    inst%d  (%.2f, %.2f, %.2f)\n", j, h.v[j][0], h.v[j][1], h.v[j][2]);
        if (++shown >= 30) break;
    }
    return 0;
}

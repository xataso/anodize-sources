// Standoff2 remaster: find the STABLE per-player position component (authorized, own
// device). posdiff/posklass proved positions are Y-up world Vec3s, but klass
// 0x70421a78f0 is a fast-churning rollback ring (310 copies, 0 referrers). The
// authoritative live state should be ONE object per player. So: tally klass instance
// counts, and for klasses with a player-count-sized population (3..20) probe field
// offsets for a Vec3 that is ground-plane plausible (small Y) and DIFFERS across
// instances. The bucket holding the known live positions == sgg (or the entity).
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ livepos.cpp -o livepos
// Run:   livepos            (stand in a live round)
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
static bool vec3(addr_t a, float& x, float& y, float& z) {
    auto p = pat(a, 12); if (!p) return false; memcpy(&x, p, 4); memcpy(&y, p + 4, 4); memcpy(&z, p + 8, 4); return true;
}
static bool groundish(float x, float y, float z) {         // Y-up world pos on a walkable plane
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    if (fabsf(x) > 8000 || fabsf(z) > 8000) return false;
    if (y < -30 || y > 120) return false;                  // vertical band
    return (fabsf(x) + fabsf(z)) > 1.0f;
}

struct KI { int count = 0; std::vector<addr_t> eg; };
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
    printf("pid=%d regions=%zu\n", pid, mem.size());

    std::unordered_map<addr_t, KI> t;
    for (auto& r : mem)
        for (size_t i = 0; i + 0x10 <= r.b.size(); i += 8) {
            addr_t K; memcpy(&K, r.b.data() + i, 8); if (!in_band(K)) continue;
            addr_t kk; if (!R(K, kk) || !in_band(kk)) continue;
            auto& ki = t[K]; ki.count++; if ((int)ki.eg.size() < 20) ki.eg.push_back(r.s + i);
        }
    printf("=== klasses tallied; probing count 3..20 for a stable varying ground Vec3 ===\n");

    struct Hit { addr_t k; int off, count; };
    std::vector<Hit> hits;
    for (auto& kv : t) {
        int c = kv.second.count; if (c < 3 || c > 20) continue;
        auto& eg = kv.second.eg; int ni = (int)eg.size();
        for (int off = 0x10; off <= 0x80; off += 4) {
            float v[20][3]; bool ok = true;
            for (int j = 0; j < ni; j++) {
                if (!vec3(eg[j] + off, v[j][0], v[j][1], v[j][2]) || !groundish(v[j][0], v[j][1], v[j][2])) { ok = false; break; }
            }
            if (!ok) continue;
            bool varies = false;
            for (int j = 1; j < ni; j++)
                if (fabsf(v[j][0] - v[0][0]) + fabsf(v[j][2] - v[0][2]) > 0.5f) varies = true;
            if (!varies) continue;
            hits.push_back({kv.first, off, c});
        }
    }
    std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.count < b.count; });
    printf("=== %zu (klass,off) candidate(s) ===\n", hits.size());
    int shown = 0;
    for (auto& h : hits) {
        auto& eg = t[h.k].eg;
        printf("klass=0x%llx off=0x%x count=%d\n", (ull)h.k, h.off, h.count);
        for (size_t j = 0; j < eg.size(); j++) {
            float x, y, z; vec3(eg[j] + h.off, x, y, z);
            printf("    obj=0x%llx (%.2f,%.2f,%.2f)\n", (ull)eg[j], x, y, z);
        }
        if (++shown >= 25) { puts("...(cap 25)"); break; }
    }
    return 0;
}

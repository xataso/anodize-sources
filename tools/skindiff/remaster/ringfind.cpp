// Standoff2 remaster: launch-stable position-ring locator (authorized, own device).
// The confirmed player-position source is a MANAGED rollback snapshot ring: one klass
// with ~100s of live instances that dedup to ~playercount ground-plane Vec3s at obj+0x14
// (Y-up). Klass addr shifts every launch, so re-find by SIGNATURE, no user walking:
// tally klass instance counts, and among ring-sized klasses (count ~80..3000) find the one
// whose +posOff Vec3 is groundish on many instances and collapses to a few distinct spots.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ ringfind.cpp -o ringfind
// Run:   ringfind [posOff=0x14]        (stand in a live round; no walking needed)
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
static addr_t g_lo = 0x7000000000ULL, g_hi = 0x8000000000ULL;   // actual slurped span, set after maps parse; ASLR relocates the heap each launch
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
static bool groundish(float x, float y, float z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    if (fabsf(x) > 4000 || fabsf(z) > 4000) return false;
    if (y < -30 || y > 120) return false;
    return (fabsf(x) + fabsf(z)) > 1.0f;
}

struct KI { int count = 0; std::vector<addr_t> eg; };   // eg capped at 64
int main(int argc, char** argv) {
    int poff = argc > 1 ? (int)strtol(argv[1], nullptr, 16) : 0x14;
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
    FILE* f = fopen(mp, "r"); char line[768];
    while (f && fgets(line, sizeof line, f)) {
        unsigned long s = 0, e = 0; char perms[8] = {};
        if (sscanf(line, "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (perms[0] != 'r' || perms[1] != 'w' || strchr(line, '/') || strchr(line, '[')) continue;  // plain-anon only (no file, no [anon:*]/[stack]/[heap])
        if (s < 0x7000000000ULL || s >= 0x8000000000ULL) continue;                                    // wide userspace mmap band; ASLR moves the heap within 0x7x each launch
        if (e - s < 0x1000 || e - s > (300ull << 20)) continue;
        RB r; r.s = s; r.e = e; r.b.resize(e - s);
        if (pread(mem_fd, r.b.data(), e - s, (off_t)s) == (ssize_t)(e - s)) mem.push_back(std::move(r));
    }
    if (f) fclose(f);
    std::sort(mem.begin(), mem.end(), [](const RB& a, const RB& b) { return a.s < b.s; });
    if (!mem.empty()) { g_lo = mem.front().s; g_hi = mem.back().e; }   // in_band now reflects where ASLR actually put the heap
    printf("pid=%d regions=%zu posOff=0x%x band=0x%llx..0x%llx\n", pid, mem.size(), poff, (ull)g_lo, (ull)g_hi);

    std::unordered_map<addr_t, KI> t;
    for (auto& r : mem)
        for (size_t i = 0; i + 0x10 <= r.b.size(); i += 8) {
            addr_t K; memcpy(&K, r.b.data() + i, 8); if (!in_band(K)) continue;
            addr_t kk; if (!R(K, kk) || !in_band(kk)) continue;      // K looks like a klass header
            auto& ki = t[K]; ki.count++; if ((int)ki.eg.size() < 64) ki.eg.push_back(r.s + i);
        }

    struct Cand { addr_t k; int count, ground, distinct; float px[24], py[24], pz[24]; };
    std::vector<Cand> cands;
    for (auto& kv : t) {
        int c = kv.second.count; if (c < 80 || c > 3000) continue;          // ring-sized
        Cand cd{}; cd.k = kv.first; cd.count = c;
        for (addr_t o : kv.second.eg) {
            float x, y, z; if (!vec3(o + poff, x, y, z) || !groundish(x, y, z)) continue;
            cd.ground++;
            int rx = (int)lroundf(x), ry = (int)lroundf(y), rz = (int)lroundf(z);
            bool dup = false;
            for (int j = 0; j < cd.distinct; j++)
                if ((int)lroundf(cd.px[j]) == rx && (int)lroundf(cd.pz[j]) == rz) { dup = true; break; }
            if (!dup && cd.distinct < 24) { cd.px[cd.distinct] = x; cd.py[cd.distinct] = y; cd.pz[cd.distinct] = z; cd.distinct++; }
        }
        if (cd.ground >= 4 && cd.distinct >= 2 && cd.distinct <= 16) cands.push_back(cd);  // players cluster
    }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.count > b.count; });
    printf("=== %zu ring candidate(s) [count desc]; the player ring = many instances, few ground spots ===\n", cands.size());
    int shown = 0;
    for (auto& cd : cands) {
        printf("klass=0x%llx count=%d ground=%d distinctSpots=%d\n", (ull)cd.k, cd.count, cd.ground, cd.distinct);
        for (int j = 0; j < cd.distinct; j++) printf("    (%.2f,%.2f,%.2f)\n", cd.px[j], cd.py[j], cd.pz[j]);
        if (++shown >= 12) { puts("...(cap 12)"); break; }
    }
    return 0;
}

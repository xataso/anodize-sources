// Standoff2 remaster: movement diff to anchor a live position vector (authorized, own
// device). Trusts NO offset. Pass A snapshots every rw-anon region and records every
// 4-aligned Vec3 that looks like map coords. Sleeps while the player WALKS. Pass B
// re-reads and reports vectors that changed by a walk-sized delta -> that's a live
// position (managed sgg or the native transform). For each hit, back-resolves the
// owning object (nearest in-band klass header below) so we learn klass + offset live.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ posdiff.cpp -o posdiff
// Run:   posdiff [sleep=7]     (be WALKING for the whole sleep window)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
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
static bool rd(addr_t a, void* o, size_t n) { return pread(mem_fd, o, n, (off_t)a) == (ssize_t)n; }

struct Reg { addr_t s, e; };
struct Cand { addr_t a; float x, y, z; };

static bool coordish(float x, float y, float z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    if (fabsf(x) > 1e5f || fabsf(y) > 1e5f || fabsf(z) > 1e5f) return false;
    int strong = (fabsf(x) >= 3 && fabsf(x) <= 6000) + (fabsf(y) >= 3 && fabsf(y) <= 6000) +
                 (fabsf(z) >= 3 && fabsf(z) <= 6000);
    if (strong < 2) return false;
    return !(x == y && y == z);
}

int main(int argc, char** argv) {
    int slp = argc > 1 ? atoi(argv[1]) : 7;
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    std::vector<Reg> regs;
    { char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
      FILE* f = fopen(mp, "r"); char line[768];
      while (f && fgets(line, sizeof line, f)) {
        unsigned long s = 0, e = 0; char perms[8] = {};
        if (sscanf(line, "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (perms[0] != 'r' || perms[1] != 'w' || strchr(line, '/') || strchr(line, '[')) continue;  // plain-anon only
        if (s < 0x7000000000ULL || s >= 0x8000000000ULL) continue;                                    // wide userspace band; ASLR moves the heap each launch
        if (e - s < 0x1000 || e - s > (300ull << 20)) continue;
        regs.push_back({s, e}); }
      if (f) fclose(f); }
    if (!regs.empty()) { g_lo = regs.front().s; g_hi = regs.back().e; }   // /proc/maps is address-sorted -> front=min, back=max

    std::vector<Cand> cs; cs.reserve(1 << 22);
    std::vector<uint8_t> buf;
    for (auto& r : regs) {
        size_t len = r.e - r.s; buf.resize(len);
        if (!rd(r.s, buf.data(), len)) continue;
        for (size_t i = 0; i + 12 <= len; i += 4) {
            float x, y, z; memcpy(&x, &buf[i], 4); memcpy(&y, &buf[i + 4], 4); memcpy(&z, &buf[i + 8], 4);
            if (coordish(x, y, z)) { cs.push_back({r.s + i, x, y, z}); if (cs.size() >= (12u << 20)) break; }
        }
        if (cs.size() >= (12u << 20)) break;
    }
    printf("pass A: %zu coord-like Vec3 candidates. WALK NOW for %ds...\n", cs.size(), slp);
    fflush(stdout);
    sleep(slp);

    // pass B: re-read regions, match candidates by address order, report walk-sized changes
    printf("pass B: diffing...\n");
    int hits = 0; size_t ci = 0;
    for (auto& r : regs) {
        while (ci < cs.size() && cs[ci].a < r.s) ci++;
        if (ci >= cs.size()) break;
        if (cs[ci].a >= r.e) continue;
        size_t len = r.e - r.s; buf.resize(len);
        if (!rd(r.s, buf.data(), len)) { while (ci < cs.size() && cs[ci].a < r.e) ci++; continue; }
        for (; ci < cs.size() && cs[ci].a < r.e; ci++) {
            size_t i = cs[ci].a - r.s; if (i + 12 > len) continue;
            float x, y, z; memcpy(&x, &buf[i], 4); memcpy(&y, &buf[i + 4], 4); memcpy(&z, &buf[i + 8], 4);
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) continue;
            if (fabsf(x) > 1e5f || fabsf(y) > 1e5f || fabsf(z) > 1e5f) continue;
            float d = fabsf(x - cs[ci].x) + fabsf(y - cs[ci].y) + fabsf(z - cs[ci].z);
            if (d < 0.25f || d > 400.0f) continue;
            addr_t base = 0, kl = 0; int foff = 0;                   // back-resolve owning object
            for (int off = 0x10; off <= 0x200; off += 4) {
                addr_t cand = cs[ci].a - off, k, kk;
                if (!rd(cand, &k, 8) || !in_band(k)) continue;
                if (!rd(k, &kk, 8) || !in_band(kk)) continue;
                base = cand; kl = k; foff = off; break;
            }
            printf("hit a=0x%llx d=%.2f  old(%.2f,%.2f,%.2f) new(%.2f,%.2f,%.2f)  obj=0x%llx klass=0x%llx off=0x%x\n",
                   (ull)cs[ci].a, d, cs[ci].x, cs[ci].y, cs[ci].z, x, y, z, (ull)base, (ull)kl, foff);
            if (++hits >= 120) { puts("...(cap)"); return 0; }
        }
    }
    printf("=== %d moving vector(s) ===\n", hits);
    return 0;
}

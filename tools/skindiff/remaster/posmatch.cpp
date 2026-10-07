// Standoff2 remaster: pinpoint the struct holding KNOWN live player positions
// (authorized, own device). We have 4 real player (x,z) from posklass. Scan every
// 4-aligned Vec3; when (x,z) matches a known player, back-resolve klass+field-offset
// and tally. The (klass,off) that matches MULTIPLE distinct players is the live
// position field; its instance count tells snapshot-ring (many) from per-player (~few).
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ posmatch.cpp -o posmatch
// Run:   posmatch [x z ...]   (default: the 4 known positions; stand still)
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
static bool rd(addr_t a, void* o, size_t n) { return pread(mem_fd, o, n, (off_t)a) == (ssize_t)n; }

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

struct Reg { addr_t s, e; };
struct Bkt { int count = 0; uint32_t mask = 0; addr_t eg = 0; };

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    float tx[16], tz[16]; int nt = 0;
    if (argc >= 3) { for (int i = 1; i + 1 < argc && nt < 16; i += 2) { tx[nt] = atof(argv[i]); tz[nt] = atof(argv[i + 1]); nt++; } }
    else { float dx[] = {-9.03f, 3.42f, -17.41f, -3.36f}, dz[] = {-17.48f, -16.88f, -17.08f, -11.27f};
           for (nt = 0; nt < 4; nt++) { tx[nt] = dx[nt]; tz[nt] = dz[nt]; } }
    const float TOL = 3.0f;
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
        if (perms[0] != 'r' || perms[1] != 'w' || strchr(line, '/')) continue;
        if (s < 0x7000000000ULL || s >= 0x7100000000ULL) continue;
        if (e - s < 0x1000 || e - s > (300ull << 20)) continue;
        regs.push_back({s, e}); }
      if (f) fclose(f); }
    printf("pid=%d targets=%d tol=%.1f regions=%zu\n", pid, nt, TOL, regs.size());

    std::unordered_map<uint64_t, Bkt> tally;
    std::vector<uint8_t> buf;
    int ri = 0;
    for (auto& r : regs) {
        size_t len = r.e - r.s;
        fprintf(stderr, "[r%d/%zu s=0x%llx len=%zuMB]\n", ri++, regs.size(), (ull)r.s, len >> 20);
        buf.resize(len);
        if (!rd(r.s, buf.data(), len)) continue;
        for (size_t i = 0; i + 12 <= len; i += 4) {
            float x, y, z; memcpy(&x, &buf[i], 4); memcpy(&y, &buf[i + 4], 4); memcpy(&z, &buf[i + 8], 4);
            if (!std::isfinite(x) || !std::isfinite(z)) continue;
            int mt = -1;
            for (int k = 0; k < nt; k++) if (fabsf(x - tx[k]) + fabsf(z - tz[k]) < TOL) { mt = k; break; }
            if (mt < 0) continue;
            addr_t a = r.s + i, base = 0, kl = 0; int foff = 0;   // back-resolve owning object
            for (int off = 0x10; off <= 0x200; off += 4) {
                addr_t cand = a - off, k, kk;
                if (!rd(cand, &k, 8) || !in_band(k)) continue;
                if (!rd(k, &kk, 8) || !in_band(kk)) continue;
                base = cand; kl = k; foff = off; break;
            }
            if (!kl) continue;
            auto& b = tally[((uint64_t)kl << 12) | (uint32_t)foff];
            b.count++; b.mask |= (1u << mt); if (!b.eg) b.eg = base;
        }
    }
    std::vector<std::pair<uint64_t, Bkt>> v(tally.begin(), tally.end());
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) {
        int pa = __builtin_popcount(a.second.mask), pb = __builtin_popcount(b.second.mask);
        return pa != pb ? pa > pb : a.second.count < b.second.count; });
    printf("=== %zu (klass,off) buckets; top by distinct players matched ===\n", v.size());
    int shown = 0;
    for (auto& e : v) {
        addr_t kl = e.first >> 12; int off = e.first & 0xfff;
        printf("klass=0x%llx off=0x%x  playersMatched=%d count=%d eg=0x%llx\n",
               (ull)kl, off, __builtin_popcount(e.second.mask), e.second.count, (ull)e.second.eg);
        if (++shown >= 30) break;
    }
    return 0;
}

// Standoff2 remaster: anatomy dumper (authorized, own device). Given a klass, group its
// live instances by rounded +posOff Vec3, and for a few examples per distinct position
// dump words 0x00..N decoded (ptr/klass, int32 pair, float32 pair). Goal: find the field
// that links a rollback-snapshot to its owner (entity/component) so we can recover team.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ slots.cpp -o slots
// Run:   slots <klassHex> [nbytes=0x70] [posOff=0x14]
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

int main(int argc, char** argv) {
    if (argc < 2) { puts("usage: slots <klassHex> [nbytes=0x70] [posOff=0x14]"); return 1; }
    addr_t KLASS = strtoull(argv[1], nullptr, 16);
    int N = argc > 2 ? (int)strtol(argv[2], nullptr, 16) : 0x70;
    int poff = argc > 3 ? (int)strtol(argv[3], nullptr, 16) : 0x14;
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
    printf("pid=%d klass=0x%llx N=0x%x posOff=0x%x\n", pid, (ull)KLASS, N, poff);

    std::vector<addr_t> inst;
    for (auto& r : mem)
        for (size_t i = 0; i + 8 <= r.b.size(); i += 8) {
            addr_t v; memcpy(&v, r.b.data() + i, 8);
            if (v == KLASS) inst.push_back(r.s + i);
        }
    printf("=== %zu instance(s); dumping <=2 per distinct pos, <=8 groups ===\n", inst.size());

    struct Key { int x, y, z; };
    std::vector<Key> seen; int groups = 0;
    for (addr_t o : inst) {
        float x, y, z; auto p = pat(o + poff, 12); if (!p) continue;
        memcpy(&x, p, 4); memcpy(&y, p + 4, 4); memcpy(&z, p + 8, 4);
        if (!std::isfinite(x) || !std::isfinite(z)) continue;
        Key k{(int)lroundf(x), (int)lroundf(y), (int)lroundf(z)};
        if (k.x == 0 && k.y == 0 && k.z == 0) continue;          // skip empty ring slots
        int cnt = 0; bool newg = true;
        for (auto& s : seen) if (s.x == k.x && s.y == k.y && s.z == k.z) { cnt++; newg = false; }
        if (newg && groups >= 8) continue;
        int total = 0; for (auto& s : seen) if (s.x == k.x && s.y == k.y && s.z == k.z) total++;
        if (total >= 2) continue;                                // <=2 dumps per position
        seen.push_back(k); if (newg) groups++;

        printf("\n-- obj=0x%llx pos(%.2f,%.2f,%.2f) --\n", (ull)o, x, y, z);
        for (int off = 0; off < N; off += 8) {
            addr_t w; if (!R(o + off, w)) break;
            float f0, f1; int32_t i0, i1;
            memcpy(&f0, (char*)&w, 4); memcpy(&f1, (char*)&w + 4, 4);
            memcpy(&i0, (char*)&w, 4); memcpy(&i1, (char*)&w + 4, 4);
            char tag[64] = "";
            if (in_band(w)) { addr_t kk; if (R(w, kk) && in_band(kk)) snprintf(tag, sizeof tag, " PTR->obj(klass=0x%llx)", (ull)kk);
                              else snprintf(tag, sizeof tag, " ptr?"); }
            printf("  +0x%02x = 0x%016llx  i(%d,%d)  f(%.3f,%.3f)%s\n",
                   off, (ull)w, i0, i1, f0, f1, tag);
        }
    }
    return 0;
}

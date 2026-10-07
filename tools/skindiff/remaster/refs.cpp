// Standoff2 remaster: referrer climb (authorized, own device). Given a heap object
// address, find every 8-aligned word in the heap that points to it, and for each
// referrer back-resolve the owning object (nearest in-band klass header below) and
// note if that owner is a szarray (bounds@+0x10==0, len@+0x18). Lets us climb
// snapshot -> ring array -> component -> entity(krm w/ NetObjectId) to recover team.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ refs.cpp -o refs
// Run:   refs <addrHex>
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
    if (argc < 2) { puts("usage: refs <addrHex>"); return 1; }
    addr_t TGT = strtoull(argv[1], nullptr, 16);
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
    printf("pid=%d refs to 0x%llx\n", pid, (ull)TGT);

    int shown = 0;
    for (auto& r : mem)
        for (size_t i = 0; i + 8 <= r.b.size(); i += 8) {
            addr_t v; memcpy(&v, r.b.data() + i, 8);
            if (v != TGT) continue;
            addr_t ref = r.s + i;
            // back-resolve nearest klass header below ref
            addr_t base = 0, kl = 0; int foff = 0;
            for (int off = 0x08; off <= 0x800; off += 8) {
                addr_t cand = ref - off, k, kk;
                if (!R(cand, k) || !in_band(k)) continue;
                if (!R(k, kk) || !in_band(kk)) continue;
                base = cand; kl = k; foff = off; break;
            }
            // is owner a szarray? (bounds@+0x10==0, len@+0x18 sane) and which element index
            char extra[96] = "";
            if (base) {
                addr_t bnd, len;
                if (R(base + 0x10, bnd) && bnd == 0 && R(base + 0x18, len) && len >= 1 && len <= 100000) {
                    long idx = ((long)foff - 0x20) / 8;
                    snprintf(extra, sizeof extra, "  szarray len=%u elem[%ld]", (uint32_t)len, idx);
                }
            }
            printf("ref@0x%llx  owner=0x%llx klass=0x%llx +0x%x%s\n",
                   (ull)ref, (ull)base, (ull)kl, foff, extra);
            if (++shown >= 60) { puts("...(cap 60)"); return 0; }
        }
    printf("=== %d referrer(s) ===\n", shown);
    return 0;
}

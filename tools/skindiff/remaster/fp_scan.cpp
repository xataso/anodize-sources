// Standoff2 remaster: managed composite fingerprint scanner (authorized, own dev).
// v2: tighter than v1. CharacterBindings-shaped object = N consecutive managed
// refs at 0x10.., but arrays/vtables also show that shape. Two extra gates kill
// them: (L2) each ref must itself be a managed object (its [ref+0] is an in-band
// klass ptr); (HET) the refs must span >=MINDISTINCT distinct klasses (an array
// holds one element type; CharacterBindings holds bones/GameObject/Animator/3
// renderers/2 materials = many). Group survivors by klass [obj+0]; the klass
// whose count ~= playercount is the winner -> anchor. Preloads heap for L2.
// Build: "$CC" -std=c++17 -O2 -static-libstdc++ fp_scan.cpp -o fp_scan
// Run:   fp_scan [nptrs=12] [mindistinct=4]   (dumps all clusters to fp_out.txt)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <unordered_map>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <vector>

using addr_t = uintptr_t;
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
static std::vector<RB> mem;                                       // sorted by s, heap preloaded
static bool R(addr_t a, addr_t& out) {                            // read 8 bytes from preloaded heap
    int lo = 0, hi = (int)mem.size() - 1;
    while (lo <= hi) { int m = (lo + hi) / 2;
        if (a < mem[m].s) hi = m - 1;
        else if (a >= mem[m].e) lo = m + 1;
        else { if (a + 8 > mem[m].e) return false;
               memcpy(&out, mem[m].b.data() + (a - mem[m].s), 8); return true; } }
    return false;
}

int main(int argc, char** argv) {
    int nptrs = argc > 1 ? atoi(argv[1]) : 12;
    int mindist = argc > 2 ? atoi(argv[2]) : 4;
    int need = nptrs - 2;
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
    std::sort(mem.begin(), mem.end(), [](const RB& a, const RB& b){ return a.s < b.s; });
    size_t total = 0; for (auto& r : mem) total += r.e - r.s;
    printf("pid=%d heap=%zu (%.0f MB) nptrs=%d need>=%d mindist=%d\n",
           pid, mem.size(), total/1048576.0, nptrs, need, mindist);

    std::unordered_map<addr_t, std::pair<int, addr_t>> tally;
    size_t span = 0x10 + (size_t)nptrs * 8;
    for (auto& r : mem) {
        for (size_t i = 0; i + span <= r.b.size(); i += 8) {
            addr_t k; memcpy(&k, r.b.data() + i, 8);
            if (!in_band(k)) continue;
            addr_t kk; if (!R(k, kk) || !in_band(kk)) continue;   // klass ptr must deref to a klass
            int ok = 0, distinct = 0; addr_t seen[16]; int ns = 0;
            for (int j = 0; j < nptrs; j++) {
                addr_t v; memcpy(&v, r.b.data() + i + 0x10 + 8*j, 8);
                if (!in_band(v)) continue;
                addr_t vk; if (!R(v, vk) || !in_band(vk)) continue; // L2: ref is a managed object
                ok++;
                bool dup = false; for (int q = 0; q < ns; q++) if (seen[q] == vk) { dup = true; break; }
                if (!dup && ns < 16) { seen[ns++] = vk; distinct++; }
            }
            if (ok < need || distinct < mindist) continue;
            auto& t = tally[k]; if (!t.first) t.second = r.s + i; t.first++;
        }
    }
    std::vector<std::pair<addr_t, std::pair<int, addr_t>>> v(tally.begin(), tally.end());
    std::sort(v.begin(), v.end(), [](auto& a, auto& b){ return a.second.first > b.second.first; });
    FILE* out = fopen("/data/local/tmp/fp_out.txt", "w");
    for (auto& e : v) if (out) fprintf(out, "klass=0x%llx count=%d eg=0x%llx\n",
        (unsigned long long)e.first, e.second.first, (unsigned long long)e.second.second);
    if (out) fclose(out);
    int shown = 0;
    for (auto& e : v) {
        printf("  klass=0x%llx  count=%d  eg=0x%llx\n",
               (unsigned long long)e.first, e.second.first, (unsigned long long)e.second.second);
        if (++shown >= 50) break;
    }
    printf("=== %zu composite klass cluster(s); full list in fp_out.txt ===\n", v.size());
    return 0;
}

// Standoff2 remaster: offset-free local-player finder (authorized, own device).
// The remaster shifted every struct offset, so the old pointer chain can't be
// trusted to re-anchor. Instead find the player by GROUND TRUTH: a triple of
// world-coordinate floats (x,y,z) that CHANGES when the user runs around but
// stays in a sane range. Snapshot heap, wait while user moves, snapshot again,
// diff for moved coordinate-triples. Each hit ~= a live position (player /
// camera / transform cache) we can then back-walk to the player object.
//
// Build: "$CC" -std=c++17 -O2 -static-libstdc++ pos_scan.cpp -o pos_scan
// Run (be IN A MATCH; keep RUNNING for the whole ~10s window): pos_scan [secs]
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <vector>

using addr_t = uintptr_t;
static int mem_fd = -1;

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

struct Reg { addr_t s, e; std::vector<uint8_t> snap; };
// il2cpp MANAGED heap band (objects + klass ptrs seen at 0x707xxxxxxx). Native
// arenas (0x6c3x) and Android dalvik heaps are NOT where managed players live.
static std::vector<Reg> heap_regions(pid_t pid) {
    std::vector<Reg> v; char path[64]; snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE* f = fopen(path, "r"); if (!f) return v;
    char line[768]; size_t cap = 0; const size_t CAP = 700ull << 20;
    while (fgets(line, sizeof line, f)) {
        unsigned long s = 0, e = 0; char perms[8] = {};
        if (sscanf(line, "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (perms[0] != 'r' || perms[1] != 'w') continue;          // writable heap only
        if (strchr(line, '/')) continue;                            // anon only (no file backing)
        if (s < 0x7000000000ULL || s >= 0x7100000000ULL) continue;  // il2cpp/Unity managed band
        size_t sz = e - s;
        if (sz < 0x1000 || sz > (300ull << 20)) continue;           // include the 256MB managed heap
        if (cap + sz > CAP) continue;
        cap += sz; v.push_back({(addr_t)s, (addr_t)e, {}});
    }
    fclose(f); return v;
}

static bool sane_coord(float f) { return std::isfinite(f) && f > -1500.f && f < 1500.f; }

int main(int argc, char** argv) {
    int secs = argc > 1 ? atoi(argv[1]) : 10;
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    auto regs = heap_regions(pid);
    size_t total = 0; for (auto& r : regs) total += r.e - r.s;
    printf("pid=%d heap regions=%zu (%.0f MB)\n", pid, regs.size(), total / 1048576.0);

    // SNAP 1
    for (auto& r : regs) {
        r.snap.resize(r.e - r.s);
        pread(mem_fd, r.snap.data(), r.snap.size(), (off_t)r.s);
    }
    printf(">>> SNAP1 done. RUN AROUND for %ds (keep moving!)...\n", secs);
    fflush(stdout);
    sleep(secs);

    // SNAP 2 + diff, streaming (reuse one buffer to bound memory)
    struct Hit { addr_t a; float x, y, z; };
    std::vector<Hit> hitv;
    std::vector<uint8_t> b2;
    for (auto& r : regs) {
        size_t len = r.e - r.s; b2.resize(len);
        if (pread(mem_fd, b2.data(), len, (off_t)r.s) != (ssize_t)len) continue;
        const uint8_t* a = r.snap.data(); const uint8_t* b = b2.data();
        for (size_t i = 0; i + 12 <= len; i += 4) {
            float x1, y1, z1, x2, y2, z2;
            memcpy(&x1, a + i, 4); memcpy(&y1, a + i + 4, 4); memcpy(&z1, a + i + 8, 4);
            memcpy(&x2, b + i, 4); memcpy(&y2, b + i + 4, 4); memcpy(&z2, b + i + 8, 4);
            if (!(sane_coord(x1) && sane_coord(y1) && sane_coord(z1) &&
                  sane_coord(x2) && sane_coord(y2) && sane_coord(z2))) continue;
            float dx = x2 - x1, dy = y2 - y1, dz = z2 - z1;
            float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (d < 0.15f || d > 30.f) continue;                 // walked, not teleport/noise
            // world position on a flat map: both horizontal axes populated, height ~stable
            if (std::fabs(x2) < 1.f || std::fabs(z2) < 1.f) continue;
            if (std::fabs(y2) > 60.f || std::fabs(dy) > 5.f) continue;
            if (hitv.size() < 50000) hitv.push_back({r.s + i, x2, y2, z2});
            i += 8;                                               // skip overlapping shifted reads
        }
        r.snap.clear(); r.snap.shrink_to_fit();                   // free as we go
    }
    // drop values that repeat at many addresses (shared constants, not a live position)
    auto key = [](const Hit& h) {
        return ((uint64_t)(int)std::lround(h.x * 16) & 0xffffff) << 24 |
               ((uint64_t)(int)std::lround(h.z * 16) & 0xffffff);
    };
    std::vector<uint64_t> keys; keys.reserve(hitv.size());
    for (auto& h : hitv) keys.push_back(key(h));
    std::sort(keys.begin(), keys.end());
    auto freq = [&](uint64_t k) {
        return (int)(std::upper_bound(keys.begin(), keys.end(), k) -
                     std::lower_bound(keys.begin(), keys.end(), k));
    };
    int shown = 0; uint64_t last = ~0ull;
    std::vector<uint64_t> printed;
    for (auto& h : hitv) {
        uint64_t k = key(h);
        if (freq(k) > 4) continue;                                // repeated constant -> skip
        bool seen = false; for (uint64_t p : printed) if (p == k) { seen = true; break; }
        if (seen) continue;
        printed.push_back(k);
        if (shown < 80)
            printf("  0x%llx  (%.2f, %.2f, %.2f)\n",
                   (unsigned long long)h.a, h.x, h.y, h.z);
        shown++;
    }
    printf("=== %zu raw hits -> %d distinct world-position candidates ===\n",
           hitv.size(), shown);
    if (!shown) puts("no hits: were you actually moving? try again running in a straight line.");
    return 0;
}

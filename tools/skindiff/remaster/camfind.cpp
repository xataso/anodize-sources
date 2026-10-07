// Standoff2 remaster: locate the camera view-projection matrix (authorized, own
// device). Positions are solved (ring @+0x14) but the ESP overlay projects world->
// screen through a 4x4 VP matrix (esp_geometry.hpp clip_point). Old camera chain is
// dead. Method: take the live ring klass, enumerate KNOWN player world positions,
// then scan every 4-aligned 16-float window; the real VP matrix is the one that
// projects those known players onto the screen (w>0, screen xy in [0,1]).
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ camfind.cpp -o camfind
// Run:   camfind <ringKlassHex> [posOff=0x14]   (in a live round, players on screen)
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

struct P { float x, y, z; };
static bool realpos(float x, float y, float z) {          // a groundish player feet pos
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    if (fabsf(x) > 4000 || fabsf(z) > 4000 || fabsf(y) > 200) return false;
    return (fabsf(x) + fabsf(z)) > 0.5f;                  // drops (0,0,0) and X=0 tracer
}

int main(int argc, char** argv) {
    if (argc < 2) { puts("usage: camfind <ringKlassHex> [posOff=0x14]"); return 1; }
    addr_t KL = strtoull(argv[1], nullptr, 16);
    int poff = argc > 2 ? (int)strtol(argv[2], nullptr, 16) : 0x14;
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

    // KNOWN player world positions = live ring instances, deduped.
    std::vector<P> kn;
    for (auto& r : mem)
        for (size_t i = 0; i + 8 <= r.b.size(); i += 8) {
            addr_t v; memcpy(&v, r.b.data() + i, 8); if (v != KL) continue;
            if (i + poff + 12 > r.b.size()) continue;
            float x, y, z; memcpy(&x, r.b.data()+i+poff, 4); memcpy(&y, r.b.data()+i+poff+4, 4); memcpy(&z, r.b.data()+i+poff+8, 4);
            if (!realpos(x, y, z)) continue;
            bool dup = false;
            for (auto& p : kn) if (lroundf(p.x)==lroundf(x) && lroundf(p.z)==lroundf(z)) { dup = true; break; }
            if (!dup && kn.size() < 24) kn.push_back({x, y, z});
        }
    printf("pid=%d ring=0x%llx regions=%zu knownPositions=%zu\n", pid, (ull)KL, mem.size(), kn.size());
    for (auto& p : kn) printf("    (%.2f,%.2f,%.2f)\n", p.x, p.y, p.z);
    if (kn.size() < 2) { puts("need >=2 live player positions (be in an active round with players on screen)"); return 4; }

    // Scan every 4-aligned 16-float window; score by how many known players it puts on-screen.
    struct Cand { long rank; addr_t a; int on; };
    std::vector<Cand> cs;
    for (auto& r : mem)
        for (size_t i = 0; i + 64 <= r.b.size(); i += 4) {
            float m[16]; memcpy(m, r.b.data() + i, 64);
            bool ok = true; int small = 0; float sq = 0;
            for (int k = 0; k < 16; k++) { if (!std::isfinite(m[k]) || fabsf(m[k]) > 1e4f) { ok = false; break; } if (fabsf(m[k]) < 10) small++; }
            if (!ok || small < 8) continue;
            float scale = std::sqrt(m[0]*m[0] + m[4]*m[4] + m[8]*m[8]);
            if (!(scale > 0.05f && scale < 200)) continue;      // horizontal proj scale (standing_box)
            int on = 0;
            for (auto& p : kn) {
                float cx = m[0]*p.x + m[4]*p.y + m[8]*p.z + m[12];
                float cy = m[1]*p.x + m[5]*p.y + m[9]*p.z + m[13];
                float cw = m[3]*p.x + m[7]*p.y + m[11]*p.z + m[15];
                if (!(cw > 0.05f) || !std::isfinite(cx) || !std::isfinite(cy)) continue;
                float sx = (cx/cw + 1)*.5f, sy = (1 - cy/cw)*.5f;
                if (sx > -0.05f && sx < 1.05f && sy > -0.15f && sy < 1.15f) on++;
            }
            if (on < 2) continue;
            int bonus = (scale > 0.3f && scale < 50) * 3 + (fabsf(m[15]) < 2) * 2 +
                        (fabsf(m[12]) < 5000 && fabsf(m[13]) < 5000 && fabsf(m[14]) < 5000);
            cs.push_back({(long)on*10 + bonus, r.s + i, on});
            if (cs.size() > 200000) break;
        }
    std::sort(cs.begin(), cs.end(), [](const Cand& a, const Cand& b) { return a.rank > b.rank; });
    printf("=== %zu VP-matrix candidate(s) [on-screen desc]; the camera = most players on-screen + matrix structure ===\n", cs.size());
    int shown = 0;
    for (auto& c : cs) {
        auto rd = [&](addr_t a, float* o) { int lo=0,hi=(int)mem.size()-1; while(lo<=hi){int md=(lo+hi)/2; if(a<mem[md].s)hi=md-1; else if(a>=mem[md].e)lo=md+1; else{memcpy(o,mem[md].b.data()+(a-mem[md].s),64);return true;}} return false; };
        float m[16]; if (!rd(c.a, m)) continue;
        printf("\naddr=0x%llx onScreen=%d/%zu scaleH=%.3f\n", (ull)c.a, c.on, kn.size(), std::sqrt(m[0]*m[0]+m[4]*m[4]+m[8]*m[8]));
        for (int row = 0; row < 4; row++) printf("    [%8.3f %8.3f %8.3f %8.3f]\n", m[row], m[row+4], m[row+8], m[row+12]);
        for (auto& p : kn) {
            float cw = m[3]*p.x + m[7]*p.y + m[11]*p.z + m[15];
            if (cw > 0.05f) { float cx=m[0]*p.x+m[4]*p.y+m[8]*p.z+m[12], cy=m[1]*p.x+m[5]*p.y+m[9]*p.z+m[13];
                printf("      (%.1f,%.1f,%.1f)->screen(%.2f,%.2f) w=%.2f\n", p.x,p.y,p.z, (cx/cw+1)*.5f,(1-cy/cw)*.5f, cw); }
        }
        if (++shown >= 15) { puts("...(cap 15)"); break; }
    }
    return 0;
}

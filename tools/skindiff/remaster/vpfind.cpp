// Standoff2 remaster: self-validating view-projection (world->clip) finder
// (authorized, own device). esp_geometry.hpp needs the FULL VP matrix (its w2s
// divides by w = m3*x+m7*y+m11*z+m15), not the pure view/transform matrix the
// rotation-diff finder surfaces. So instead of eyeballing matrices, use the
// position ring as GROUND TRUTH: enumerate live player world positions from the
// ring klass, then find the 16-float window that projects those points onto the
// screen (w>0, NDC in range) under esp_geometry's exact convention. The matrix
// that maps known-good world points to sane screen points IS the VP. No pan, no
// convention guessing.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ vpfind.cpp -o vpfind
// Run:   vpfind <ringKlassHex> [posOff=0x14]     (alive in a live round; players spread on the map help)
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
static bool groundish(float x, float y, float z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    if (fabsf(x) > 4000 || fabsf(z) > 4000) return false;
    if (y < -30 || y > 120) return false;
    return sqrtf(x*x + z*z) > 6.0f;        // a real map coord, not a unit direction/quaternion lane
}
// transform-snapshot signature: a unit quaternion (sumsq~=1, bounded, genuinely rotated).
static bool unit_quat(const float* q) {
    for (int k = 0; k < 4; k++) if (!std::isfinite(q[k]) || fabsf(q[k]) > 1.05f) return false;
    float s = q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3];
    if (s < 0.9f || s > 1.1f) return false;
    int nz = 0; for (int k = 0; k < 4; k++) if (fabsf(q[k]) > 0.05f) nz++;
    return nz >= 2;
}

// esp_geometry.hpp clip: column-major, w = row 3. Screen: ((x/w+1)/2,(1-y/w)/2).
struct Clip { float x, y, w; };
static Clip clip_of(float px, float py, float pz, const float m[16]) {
    return {m[0]*px + m[4]*py + m[8]*pz + m[12],
            m[1]*px + m[5]*py + m[9]*pz + m[13],
            m[3]*px + m[7]*py + m[11]*pz + m[15]};
}

struct WP { float x, y, z; int hits; };

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    int poff = argc > 1 ? (int)strtol(argv[1], nullptr, 16) : 0;   // optional, unused in signature mode
    (void)poff;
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
    printf("pid=%d regions=%zu band=0x%llx..0x%llx\n", pid, mem.size(), (ull)g_lo, (ull)g_hi);
    // Ground truth (launch-stable, no klass): scan the transform-snapshot signature
    // [unit quaternion][groundish Vec3]; the rollback ring stores many copies of each
    // live entity, so sort distinct spots by hit count and keep the top few - those are
    // the real players/entities currently in the world. These feed the VP projection test.
    std::vector<WP> all;
    for (auto& r : mem) {
        const uint8_t* b = r.b.data(); size_t len = r.b.size();
        for (size_t i = 0; i + 28 <= len; i += 4) {
            float q[4]; memcpy(q, b + i, 16);
            if (!unit_quat(q)) continue;
            float x, y, z; memcpy(&x, b + i + 16, 4); memcpy(&y, b + i + 20, 4); memcpy(&z, b + i + 24, 4);
            if (!groundish(x, y, z)) continue;
            bool dup = false;
            for (auto& s : all) { float dx=s.x-x, dz=s.z-z; if (dx*dx+dz*dz < 4.0f) { s.hits++; dup=true; break; } }
            if (!dup && all.size() < 256) all.push_back({x, y, z, 1});
        }
    }
    std::sort(all.begin(), all.end(), [](const WP& a, const WP& b){ return a.hits > b.hits; });
    std::vector<WP> spots;                 // top distinct spots by ring multiplicity = real entities
    for (auto& s : all) { if (s.hits < 20) break; spots.push_back(s); if (spots.size() >= 16) break; }
    printf("signature spots (top by hits): %zu of %zu distinct\n", spots.size(), all.size());
    for (auto& s : spots) printf("    (%.2f,%.2f,%.2f) x%d\n", s.x, s.y, s.z, s.hits);
    if (spots.size() < 2) { puts("need >=2 real spots (be alive in a populated round)"); return 4; }
    // PLACEHOLDER_SCAN
    // Scan every 4-aligned 16-float window as a candidate world->clip VP. The
    // first finder was fooled by (a) near-zero matrices that collapse every point
    // onto one pixel and (b) rank-deficient matrices that ignore a world axis - both
    // scored max. Fix: require the world->clip 3x3 to be FULL RANK (every world axis
    // contributes) and require the on-screen spots to be SPREAD (distinct players ->
    // distinct pixels). Don't reward "all spots on-screen": in a real match most
    // players are behind the camera (w<0), so the true VP legitimately projects only
    // the few it faces. Rank by (on-screen count, then spread).
    struct Cand { addr_t a; int score; float spread; float m[16]; };
    std::vector<Cand> best;
    const int NS = (int)spots.size();
    for (auto& r : mem) {
        const uint8_t* base = r.b.data(); size_t len = r.b.size();
        for (size_t i = 0; i + 64 <= len; i += 4) {
            float m[16]; memcpy(m, base + i, 64);
            bool ok = true; for (int k = 0; k < 16; k++) if (!std::isfinite(m[k]) || fabsf(m[k]) > 1e4f) { ok = false; break; }
            if (!ok) continue;
            // world->clip 3x3: rows (clip.x,clip.y,clip.w) over (x,y,z).
            float ax=m[0],ay=m[4],az=m[8], bx=m[1],by=m[5],bz=m[9], cx=m[3],cy=m[7],cz=m[11];
            float nX=ax*ax+bx*bx+cx*cx, nY=ay*ay+by*by+cy*cy, nZ=az*az+bz*bz+cz*cz;
            if (nX<0.01f || nY<0.01f || nZ<0.01f) continue;         // an ignored world axis -> not a real VP
            float det = ax*(by*cz-bz*cy) - ay*(bx*cz-bz*cx) + az*(bx*cy-by*cx);
            if (fabsf(det) < 1e-3f) continue;                       // rank-deficient / degenerate
            int score = 0; float minx=2,maxx=-2,miny=2,maxy=-2;
            for (auto& s : spots) {
                Clip c = clip_of(s.x, s.y, s.z, m);
                if (!std::isfinite(c.x) || !std::isfinite(c.y) || !std::isfinite(c.w) || c.w < 0.05f) continue;
                float nx = c.x / c.w, ny = c.y / c.w;
                if (fabsf(nx) > 1.15f || fabsf(ny) > 1.15f) continue;
                score++; minx=std::min(minx,nx); maxx=std::max(maxx,nx); miny=std::min(miny,ny); maxy=std::max(maxy,ny);
            }
            if (score < 2) continue;
            float spread = std::min(maxx-minx, maxy-miny);
            if (spread < 0.12f) continue;                           // collapsed to a point -> reject
            Cand cd; cd.a = r.s + i; cd.score = score; cd.spread = spread; memcpy(cd.m, m, 64);
            best.push_back(cd);
            if (best.size() > 4000) { std::sort(best.begin(), best.end(), [](const Cand& a, const Cand& b){return a.score!=b.score?a.score>b.score:a.spread>b.spread;}); best.resize(2000); }
        }
    }
    std::sort(best.begin(), best.end(), [](const Cand& a, const Cand& b){ return a.score!=b.score ? a.score>b.score : a.spread>b.spread; });
    printf("=== %zu VP candidate(s): >=2 spots on-screen, full-rank, spread ===\n", best.size());
    int shown = 0;
    for (auto& cd : best) {
        printf("\nVP addr=0x%llx score=%d/%d spread=%.3f\n", (ull)cd.a, cd.score, NS, cd.spread);
        for (int row = 0; row < 4; row++)
            printf("   [%9.4f %9.4f %9.4f %9.4f]\n", cd.m[row], cd.m[row+4], cd.m[row+8], cd.m[row+12]);
        puts("   spot -> screenNDC (x/w, y/w), pixels@1080x2400 landscape:");
        for (auto& s : spots) {
            Clip c = clip_of(s.x, s.y, s.z, cd.m);
            if (c.w < 0.05f) { printf("     (%.1f,%.1f,%.1f) BEHIND w=%.3f\n", s.x, s.y, s.z, c.w); continue; }
            float nx = c.x / c.w, ny = c.y / c.w;
            printf("     (%.1f,%.1f,%.1f) ndc(%.2f,%.2f) px(%.0f,%.0f)\n",
                   s.x, s.y, s.z, nx, ny, (nx+1)*0.5f*2400.f, (1-ny)*0.5f*1080.f);
        }
        if (++shown >= 8) { puts("...(cap 8)"); break; }
    }
    if (best.empty()) puts("no VP found: try more players on screen, or the ring klass/posOff may be wrong.");
    return 0;
}

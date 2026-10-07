// Standoff2 remaster: launch-stable box ESP, standalone writer (authorized, own device).
// Combines the two things this session proved:
//   positions = TRANSFORM-SNAPSHOT signature  [unit quaternion][groundish Vec3]  (no klass,
//               no fixed offset, no walking - survives ASLR relaunch), and
//   view-proj = self-validating 16-float scan: the matrix that projects those live positions
//               onto the screen under esp_geometry's exact convention IS the VP.
// It then builds boxes with the SHIPPED esp_geometry standing_box() and publishes the SHIPPED
// Frame protocol to the overlay file, so the existing Java overlay renders it with no changes.
// Team-blind for now (draws every live entity); identity/team is the next open problem.
// READ-ONLY on game memory (O_RDONLY pread); never injects; never touches anodize_vm.cfg.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ -I<app/src/main/cpp> espwrite.cpp -o espwrite
// Run:   espwrite [outPath] [stopPath]      (alive in a populated round)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "esp_geometry.hpp"

using addr_t = uintptr_t;
using ull = unsigned long long;
static int mem_fd = -1;
static addr_t g_lo = 0x7000000000ULL, g_hi = 0x8000000000ULL;   // set dynamically after maps parse; ASLR relocates the heap each launch
static bool in_band(addr_t v) { return v >= g_lo && v < g_hi; }

static uint64_t elapsed_ms() {
    timespec t{}; clock_gettime(CLOCK_BOOTTIME, &t);
    return uint64_t(t.tv_sec)*1000 + t.tv_nsec/1000000;
}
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
static bool groundish(float x, float y, float z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    if (fabsf(x) > 4000 || fabsf(z) > 4000) return false;
    if (y < -30 || y > 120) return false;
    return sqrtf(x*x + z*z) > 6.0f;        // a real map coord, not a unit direction / next quaternion lane
}
static bool unit_quat(const float* q) {
    for (int k = 0; k < 4; k++) if (!std::isfinite(q[k]) || fabsf(q[k]) > 1.05f) return false;
    float s = q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3];
    if (s < 0.9f || s > 1.1f) return false;
    int nz = 0; for (int k = 0; k < 4; k++) if (fabsf(q[k]) > 0.05f) nz++;
    return nz >= 2;
}

struct Region { addr_t s, e; };
struct Spot { float x, y, z; int hits; };
static std::vector<Region> g_regions;
static std::vector<uint8_t> g_buf;         // reused per-region read buffer

static bool read_regions(pid_t pid) {       // rw plain-anon only, dynamic band (the ASLR fix)
    g_regions.clear();
    char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
    FILE* f = fopen(mp, "r"); if (!f) return false;
    char line[768]; addr_t lo = ~0ULL, hi = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long s = 0, e = 0; char perms[8] = {};
        if (sscanf(line, "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (perms[0] != 'r' || perms[1] != 'w' || strchr(line, '/') || strchr(line, '[')) continue;
        if (s < 0x7000000000ULL || s >= 0x8000000000ULL) continue;
        if (e - s < 0x1000 || e - s > (300ull << 20)) continue;
        g_regions.push_back({(addr_t)s, (addr_t)e}); if (s < lo) lo = s; if (e > hi) hi = e;
    }
    fclose(f);
    if (g_regions.empty()) return false;
    g_lo = lo; g_hi = hi;                   // in_band now reflects where ASLR put the heap this launch
    return true;
}

// Signature-scan one buffer, merging into spots (dedup within 2m XZ, counting multiplicity).
static void scan_positions(const uint8_t* b, size_t len, std::vector<Spot>& spots) {
    for (size_t i = 0; i + 28 <= len; i += 4) {
        float q[4]; memcpy(q, b + i, 16);
        if (!unit_quat(q)) continue;
        float x, y, z; memcpy(&x, b + i + 16, 4); memcpy(&y, b + i + 20, 4); memcpy(&z, b + i + 24, 4);
        if (!groundish(x, y, z)) continue;
        bool dup = false;
        for (auto& s : spots) { float dx = s.x-x, dz = s.z-z; if (dx*dx+dz*dz < 4.0f) { s.hits++; dup = true; break; } }
        if (!dup && spots.size() < 256) spots.push_back({x, y, z, 1});
    }
}
static constexpr int MIN_HITS = 20;        // a spot seen in >=20 ring copies = a real tracked entity

// world->clip 3x3 must be full-rank (every world axis contributes) - the gate that killed
// vpfind's near-zero / rank-deficient false positives.
static bool vp_sane(const float* m) {
    for (int k = 0; k < 16; k++) if (!std::isfinite(m[k]) || fabsf(m[k]) > 1e4f) return false;
    float ax=m[0],ay=m[4],az=m[8], bx=m[1],by=m[5],bz=m[9], cx=m[3],cy=m[7],cz=m[11];
    float nX=ax*ax+bx*bx+cx*cx, nY=ay*ay+by*by+cy*cy, nZ=az*az+bz*bz+cz*cz;
    if (nX<0.01f || nY<0.01f || nZ<0.01f) return false;
    float det = ax*(by*cz-bz*cy) - ay*(bx*cz-bz*cx) + az*(bx*cy-by*cx);
    return fabsf(det) >= 1e-3f;
}
// Score a candidate against ground-truth spots: on-screen count + NDC spread (distinct players
// must land on distinct pixels). Returns score, sets spread.
static int vp_score(const float* m, const std::vector<Spot>& gt, float& spread) {
    int score = 0; float minx=2,maxx=-2,miny=2,maxy=-2;
    for (auto& s : gt) {
        ClipPoint c = clip_point({s.x,s.y,s.z}, m);
        if (!finite_clip(c) || c.w < 0.05f) continue;
        float nx = c.x/c.w, ny = c.y/c.w;
        if (fabsf(nx) > 1.15f || fabsf(ny) > 1.15f) continue;
        score++; minx=std::min(minx,nx); maxx=std::max(maxx,nx); miny=std::min(miny,ny); maxy=std::max(maxy,ny);
    }
    spread = score ? std::min(maxx-minx, maxy-miny) : 0.f;
    return score;
}
static void merge_spot(std::vector<Spot>& into, const Spot& s) {
    for (auto& t : into) { float dx=t.x-s.x, dz=t.z-s.z; if (dx*dx+dz*dz < 4.0f) { t.hits += s.hits; return; } }
    if (into.size() < 256) into.push_back(s);
}

static Region g_pos_region{0,0};           // the heap region that holds the position ring
static float  g_vp[16];                    // last good view-projection
static addr_t g_vp_addr = 0;               // its live address (re-read every frame)

// Full acquire: find the position ring region + lock the VP address. Costs two passes over
// the heap (~1-2s) so it runs only on start / pid change / when tracking loses the VP.
static bool acquire(pid_t pid) {
    if (!read_regions(pid)) return false;
    uint64_t t1 = elapsed_ms();
    std::vector<Spot> spots; addr_t bestRegion = 0; int bestRegionHits = -1;
    for (auto& r : g_regions) {
        size_t len = r.e - r.s; g_buf.resize(len);
        if (pread(mem_fd, g_buf.data(), len, (off_t)r.s) != (ssize_t)len) continue;
        std::vector<Spot> tmp; scan_positions(g_buf.data(), len, tmp);
        int rh = 0; for (auto& s : tmp) rh += s.hits;
        if (rh > bestRegionHits) { bestRegionHits = rh; bestRegion = r.s; }
        for (auto& s : tmp) merge_spot(spots, s);
    }
    for (auto& r : g_regions) if (r.s == bestRegion) { g_pos_region = r; break; }
    std::sort(spots.begin(), spots.end(), [](const Spot& a, const Spot& b){ return a.hits > b.hits; });
    std::vector<Spot> gt;
    for (auto& s : spots) { if (s.hits < MIN_HITS) break; gt.push_back(s); if (gt.size() >= 16) break; }
    printf("acquire: pid=%d regions=%zu posRegion=0x%llx gt=%zu  pos %llums\n",
           pid, g_regions.size(), (ull)g_pos_region.s, gt.size(), (ull)(elapsed_ms()-t1));
    if (gt.size() < 2) { puts("  <2 ground-truth spots - need a populated round"); return false; }
    // VP self-find over ~1GB of heap: step 8 (VP/Matrix4x4 fields are >=8-aligned in
    // practice -> 2x fewer windows), skip all-zero windows cheaply, heartbeat every
    // 128MB, and stop early once an UNAMBIGUOUS VP shows up (lots of GT on screen, well
    // spread) so a clear camera returns in a fraction of the full sweep.
    const int gtN = (int)gt.size();
    const int earlyScore = std::max(6, (gtN * 3) / 5);
    int bestScore = 0; float bestSpread = 0; addr_t bestAddr = 0; float bestM[16];
    uint64_t t2 = elapsed_ms(); size_t scanned = 0, nextBeat = 128ull << 20; bool done = false;
    for (auto& r : g_regions) {
        if (done) break;
        size_t len = r.e - r.s; g_buf.resize(len);
        if (pread(mem_fd, g_buf.data(), len, (off_t)r.s) != (ssize_t)len) { scanned += len; continue; }
        const uint8_t* base = g_buf.data();
        for (size_t i = 0; i + 64 <= len; i += 8) {
            float m0, m5; memcpy(&m0, base + i, 4); memcpy(&m5, base + i + 20, 4);
            if (m0 == 0.0f && m5 == 0.0f) continue;       // zero/sparse window - cheap bail
            float m[16]; memcpy(m, base + i, 64);
            if (!vp_sane(m)) continue;
            float spread; int score = vp_score(m, gt, spread);
            if (score < 2 || spread < 0.12f) continue;
            if (score > bestScore || (score == bestScore && spread > bestSpread)) {
                bestScore = score; bestSpread = spread; bestAddr = r.s + i; memcpy(bestM, m, 64);
                if (bestScore >= earlyScore && bestSpread >= 0.30f) { done = true; break; }
            }
        }
        scanned += len;
        if (scanned >= nextBeat) { printf("  vp scan %zuMB best=%d/%d spread=%.2f\n", scanned >> 20, bestScore, gtN, bestSpread); nextBeat += 128ull << 20; }
    }
    printf("  vp pass %llums\n", (ull)(elapsed_ms() - t2));
    if (!bestAddr) { puts("  no VP candidate - camera may face away from all spots; retry alive & looking at players"); return false; }
    g_vp_addr = bestAddr; memcpy(g_vp, bestM, 64);
    printf("  VP locked @0x%llx score=%d/%d spread=%.3f%s\n", (ull)g_vp_addr, bestScore, gtN, bestSpread, done ? " (early)" : "");
    return true;
}
static bool publish(const char* path, const Frame& frame) {   // atomic tmp->rename, like the shipped esp
    char tmp[512]; snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666); if (fd < 0) return false;
    size_t size = FRAME_HEADER + (size_t)frame.count * sizeof(EspPlayer);
    if (write(fd, &frame, size) == (ssize_t)size && fchmod(fd, 0666) == 0) {
        close(fd); if (rename(tmp, path) == 0) return true;
    } else close(fd);
    unlink(tmp); return false;
}

static Frame g_frame;      // static: ~294KB, keep it off the stack

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const char* pkg = "com.axlebolt.standoff2";
    const char* out = argc > 1 ? argv[1] : "/data/data/com.axlebolt.standoff2/anodize_visuals.bin";
    char stopbuf[512]; snprintf(stopbuf, sizeof stopbuf, "%s.stop", out);
    const char* stop = argc > 2 ? argv[2] : stopbuf;
    puts("espwrite: remaster box ESP (signature positions + self-found VP, team-blind)");
    pid_t pid = -1; uint64_t last_spots = 0, vp_lost_since = 0, last_log = 0;
    while (access(stop, F_OK) != 0) {
        uint64_t t0 = elapsed_ms();
        if (pid <= 0 || kill(pid, 0) != 0) {                  // (re)attach
            if (mem_fd >= 0) close(mem_fd); mem_fd = -1; g_vp_addr = 0; g_pos_region = {0,0};
            pid = find_pid(pkg);
            if (pid > 0) { char p[64]; snprintf(p, sizeof p, "/proc/%d/mem", pid); mem_fd = open(p, O_RDONLY); }
            if (pid <= 0 || mem_fd < 0) { puts("espwrite: waiting for game / root"); usleep(500000); continue; }
        }
        if (!g_vp_addr || !g_pos_region.e) {                  // full acquire (start / after loss)
            if (!acquire(pid)) { usleep(400000); continue; }
            last_spots = vp_lost_since = 0;
        }
        // --- track: re-scan only the position ring region + re-read the cached VP (cheap) ---
        std::vector<Spot> spots;
        size_t len = g_pos_region.e - g_pos_region.s; g_buf.resize(len);
        if (pread(mem_fd, g_buf.data(), len, (off_t)g_pos_region.s) == (ssize_t)len)
            scan_positions(g_buf.data(), len, spots);
        std::sort(spots.begin(), spots.end(), [](const Spot& a, const Spot& b){ return a.hits > b.hits; });
        uint64_t now = elapsed_ms();
        if (!spots.empty() && spots.front().hits >= MIN_HITS) last_spots = now;
        else if (last_spots && now - last_spots > 1500) { g_vp_addr = 0; continue; }   // ring moved -> reacquire

        float m[16]; bool vp_ok = pread(mem_fd, m, 64, (off_t)g_vp_addr) == 64 && vp_sane(m);
        if (vp_ok) { memcpy(g_vp, m, 64); vp_lost_since = 0; }
        else { if (!vp_lost_since) vp_lost_since = now; if (now - vp_lost_since > 1000) { g_vp_addr = 0; continue; } }

        g_frame = Frame{}; g_frame.magic = FRAME_MAGIC; g_frame.features = ESP_BOXES;
        g_frame.pid = (uint32_t)pid; g_frame.timestamp = now;
        for (auto& s : spots) {
            if (s.hits < MIN_HITS || g_frame.count >= (uint32_t)MAX_BOXES) break;
            Box box; if (!standing_box({s.x,s.y,s.z}, g_vp, box)) continue;
            EspPlayer& p = g_frame.players[g_frame.count++];
            p.box = box; p.segment_count = 0; p.part_count = 0; p.health = -1; p.distance = -1; p.info = 0;
        }
        bool ok = publish(out, g_frame);
        if (now - last_log > 1000) {
            last_log = now;
            printf("track: spots>=%d:%u  boxes=%u  vp=%s  publish=%s\n", MIN_HITS,
                   (unsigned)std::count_if(spots.begin(), spots.end(), [](const Spot& s){ return s.hits >= MIN_HITS; }),
                   g_frame.count, vp_ok ? "ok" : "stale", ok ? "ok" : "FAIL");
        }
        int spent = (int)(elapsed_ms() - t0);
        usleep((unsigned)std::max(5, 16 - spent) * 1000);     // ~60Hz cap; big ring reads naturally pace slower
    }
    unlink(out);
    puts("espwrite: stopped");
    return 0;
}




// Standoff2 remaster: launch-stable player-position finder via TRANSFORM-SNAPSHOT
// signature (authorized, own device). objdump proved the per-entity snapshot layout:
//   entry+0x00 klass ptr | entry+0x10 unit quaternion (4f) | entry+0x20 position Vec3.
// A unit quaternion (x^2+y^2+z^2+w^2 ~= 1) IMMEDIATELY followed by a groundish Vec3 is a
// razor-specific pattern - engine transforms, not float noise. No per-launch klass, no
// name, no fixed offset: scan rw-anon for [unit-quat][groundish-pos], dedup by rounded
// (x,z) -> live player/entity positions = the ESP feed. This is what esp.cpp will do.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ posscan.cpp -o posscan
// Run:   posscan            (alive in a populated round)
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

static bool groundish(float x, float y, float z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    if (fabsf(x) > 4000 || fabsf(z) > 4000) return false;
    if (y < -30 || y > 120) return false;
    float h = sqrtf(x*x + z*z);
    if (h < 6.0f) return false;        // a real map coord, not a unit direction/next quaternion lane
    return true;
}
// unit quaternion: normalized (sumsq ~= 1), bounded, and genuinely rotated (not a lone 1.0
// then coords) -> at least two components clearly non-zero.
static bool unit_quat(const float* q) {
    for (int k = 0; k < 4; k++) if (!std::isfinite(q[k]) || fabsf(q[k]) > 1.05f) return false;
    float s = q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3];
    if (s < 0.9f || s > 1.1f) return false;
    int nz = 0; for (int k = 0; k < 4; k++) if (fabsf(q[k]) > 0.05f) nz++;
    return nz >= 2;
}

struct Spot { float x, y, z; int hits; };

int main(int argc, char** argv) {
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    struct Reg { addr_t s, e; }; std::vector<Reg> regs;
    { char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
      FILE* f = fopen(mp, "r"); char line[768];
      while (f && fgets(line, sizeof line, f)) {
        unsigned long s = 0, e = 0; char perms[8] = {};
        if (sscanf(line, "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (perms[0] != 'r' || perms[1] != 'w' || strchr(line, '/') || strchr(line, '[')) continue;
        if (s < 0x7000000000ULL || s >= 0x8000000000ULL) continue;
        if (e - s < 0x1000 || e - s > (300ull << 20)) continue;
        regs.push_back({s, e}); }
      if (f) fclose(f); }

    std::vector<Spot> spots; int raw = 0;
    std::vector<uint8_t> buf;
    for (auto& r : regs) {
        size_t len = r.e - r.s; buf.resize(len);
        if (pread(mem_fd, buf.data(), len, (off_t)r.s) != (ssize_t)len) continue;
        for (size_t i = 0; i + 28 <= len; i += 4) {
            float q[4], px, py, pz;
            memcpy(q, &buf[i], 16);
            if (!unit_quat(q)) continue;
            memcpy(&px, &buf[i + 16], 4); memcpy(&py, &buf[i + 20], 4); memcpy(&pz, &buf[i + 24], 4);
            if (!groundish(px, py, pz)) continue;
            raw++;
            bool dup = false;      // merge interpolation jitter: same player within ~2m in XZ
            for (auto& s : spots) { float dx = s.x - px, dz = s.z - pz; if (dx*dx + dz*dz < 4.0f) { s.hits++; dup = true; break; } }
            if (!dup && spots.size() < 128) spots.push_back({px, py, pz, 1});
        }
    }
    std::sort(spots.begin(), spots.end(), [](const Spot& a, const Spot& b){ return a.hits > b.hits; });
    printf("pid=%d regions=%zu rawMatches=%d distinctSpots=%zu\n", pid, regs.size(), raw, spots.size());
    puts("spot (x,y,z)  xHits  [hits>=3 = a real tracked entity; 1-2 = likely noise]");
    for (auto& s : spots)
        printf("   (%8.2f,%7.2f,%8.2f)  x%d\n", s.x, s.y, s.z, s.hits);
    return 0;
}

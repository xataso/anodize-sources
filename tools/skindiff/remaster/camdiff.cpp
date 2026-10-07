// Standoff2 remaster: locate the camera view/VP matrix by ROTATION-DIFF (authorized,
// own device). Works solo (no enemies needed): a view matrix's 3x3 rotation part
// changes when you pan the view but keeps its Frobenius norm (rotation preserves
// length) - unlike animation/particle float noise. Snapshot all matrix-ish 16-float
// windows, user pans ~6s, re-read; keep windows whose rotation part rotated (>=4
// entries changed) while norm held. Eyeball the proper VP among survivors.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ camdiff.cpp -o camdiff
// Run:   camdiff [dwellSec=6]   (alive+spawned; sweep view left/right/up/down while it waits)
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

static const int R9[9] = {0,1,2,4,5,6,8,9,10};       // 3x3 rotation entries in a 4x4
static float rotF(const float* m) { float s = 0; for (int k : R9) s += m[k]*m[k]; return s; }
static bool matrixish(const float* m) {
    for (int k = 0; k < 16; k++) if (!std::isfinite(m[k]) || fabsf(m[k]) > 1e5f) return false;
    for (int k : R9) if (fabsf(m[k]) > 4.0f) return false;   // rotation/proj entries bounded (rot<=1, VP<=~2.4); kills junk where one big value spoofs norm-hold
    float sc = std::sqrt(m[0]*m[0]+m[4]*m[4]+m[8]*m[8]);     // 3x3 column norms
    float sv = std::sqrt(m[1]*m[1]+m[5]*m[5]+m[9]*m[9]);
    float sz = std::sqrt(m[2]*m[2]+m[6]*m[6]+m[10]*m[10]);
    return sc > 0.5f && sc < 3 && sv > 0.5f && sv < 3 && sz > 0.3f && sz < 3;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    int dwell = argc > 1 ? (int)strtol(argv[1], nullptr, 10) : 6;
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
        if (perms[0] != 'r' || perms[1] != 'w' || strchr(line, '/')) continue;
        if (s < 0x7000000000ULL || s >= 0x7100000000ULL) continue;
        if (e - s < 0x1000 || e - s > (300ull << 20)) continue;
        regs.push_back({s, e}); }
      if (f) fclose(f); }

    struct C { addr_t a; float m[16]; };
    std::vector<C> cs;
    std::vector<uint8_t> buf;
    for (auto& r : regs) {
        size_t len = r.e - r.s; buf.resize(len);
        if (!rd(r.s, buf.data(), len)) continue;
        for (size_t i = 0; i + 64 <= len; i += 4) {
            float m[16]; memcpy(m, &buf[i], 64);
            if (!matrixish(m)) continue;
            C c; c.a = r.s + i; memcpy(c.m, m, 64); cs.push_back(c);
            if (cs.size() > 400000) break;
        }
    }
    printf("pid=%d regions=%zu matrixish=%zu\n", pid, regs.size(), cs.size());
    printf(">>> PAN THE VIEW (left/right/up/down) NOW for %d s, keep moving <<<\n", dwell);
    sleep(dwell);

    int kept = 0;
    for (auto& c : cs) {
        float m2[16]; if (!rd(c.a, m2, 64) || !matrixish(m2)) continue;
        int chg = 0; for (int k : R9) if (fabsf(m2[k] - c.m[k]) > 1e-3f) chg++;
        float f1 = rotF(c.m), f2 = rotF(m2);
        if (chg < 4 || fabsf(f2 - f1) > 0.06f*f1 + 0.02f) continue;   // rotated but norm held
        printf("\naddr=0x%llx rotChanged=%d rotF=%.3f scaleH=%.3f\n",
               (ull)c.a, chg, f1, std::sqrt(c.m[0]*c.m[0]+c.m[4]*c.m[4]+c.m[8]*c.m[8]));
        for (int row = 0; row < 4; row++)
            printf("   before[%8.3f %8.3f %8.3f %8.3f]  after[%8.3f %8.3f %8.3f %8.3f]\n",
                   c.m[row], c.m[row+4], c.m[row+8], c.m[row+12],
                   m2[row], m2[row+4], m2[row+8], m2[row+12]);
        if (++kept >= 40) { puts("...(cap 40)"); break; }
    }
    printf("=== %d rotation-diff survivor(s) ===\n", kept);
    return 0;
}

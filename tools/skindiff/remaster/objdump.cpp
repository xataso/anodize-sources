// Standoff2 remaster: raw object/structure dumper (authorized, own device). Given an
// address, hexdump N qwords: for each 8-byte word show whether it's an in-band pointer
// (and whether *ptr is also in-band -> klass-like), and interpret the 4-byte lanes as
// floats. Used to decide the real player-object layout (klass@+0? pos Vec3 at which
// offset? uniform type?) instead of guessing offsets from a stale dump.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ objdump.cpp -o objdump
// Run:   objdump <addrHex> [qwords=48]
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
static addr_t g_lo = 0x7000000000ULL, g_hi = 0x8000000000ULL;
static bool in_band(addr_t v) { return v >= g_lo && v < g_hi; }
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

int main(int argc, char** argv) {
    if (argc < 2) { puts("usage: objdump <addrHex> [qwords=48]"); return 1; }
    addr_t a0 = (addr_t)strtoull(argv[1], nullptr, 16);
    int nq = argc > 2 ? atoi(argv[2]) : 48;
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    { char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
      FILE* f = fopen(mp, "r"); char line[768]; addr_t lo = ~0ULL, hi = 0;
      while (f && fgets(line, sizeof line, f)) {
        unsigned long s = 0, e = 0; char perms[8] = {};
        if (sscanf(line, "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (perms[0] != 'r' || perms[1] != 'w' || strchr(line, '/') || strchr(line, '[')) continue;
        if (s < 0x7000000000ULL || s >= 0x8000000000ULL) continue;
        if (s < lo) lo = s; if (e > hi) hi = e; }
      if (f) fclose(f); if (hi) { g_lo = lo; g_hi = hi; } }
    printf("pid=%d band=0x%llx..0x%llx\n", pid, (ull)g_lo, (ull)g_hi);
    printf("dump 0x%llx (%d qwords):\n", (ull)a0, nq);
    for (int q = 0; q < nq; q++) {
        addr_t a = a0 + q * 8; uint64_t w = 0;
        if (!rd(a, &w, 8)) { printf("  +0x%03x  <unreadable>\n", q * 8); continue; }
        float f0, f1; memcpy(&f0, (uint8_t*)&w, 4); memcpy(&f1, (uint8_t*)&w + 4, 4);
        bool ptr = in_band((addr_t)w); bool klass = false;
        if (ptr) { uint64_t t; if (rd((addr_t)w, &t, 8) && in_band((addr_t)t)) klass = true; }
        printf("  +0x%03x  %016llx  %-6s  f32[% .3f % .3f]  u32[%u %u]\n",
               q * 8, (ull)w, klass ? "KLASS?" : (ptr ? "ptr" : ""),
               f0, f1, (unsigned)(w & 0xffffffff), (unsigned)(w >> 32));
    }
    return 0;
}

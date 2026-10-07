// Standoff2 remaster: validate the full ESP offset chain for a candidate
// PLAYER_MANAGER RVA (authorized, own device). Dumps every offset esp.cpp
// relies on so we can see which survived the remaster and which shifted.
// Build: "$CC" -std=c++17 -O2 -static-libstdc++ verify.cpp -o verify
// Run (in a match): verify 0xc253168
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

using addr_t = uintptr_t;
static int mem_fd = -1;
template <typename T> static bool rd(addr_t at, T& out) {
    return at > 0x10000 && pread(mem_fd, &out, sizeof out, (off_t)at) == (ssize_t)sizeof out;
}
static bool ptr(addr_t p) { return p > 0x10000 && p < 0x0000FFFFFFFFFFFFull; }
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
static addr_t unity_base(pid_t pid) {
    char path[64]; snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE* f = fopen(path, "r"); if (!f) return 0;
    char line[768]; addr_t best = 0; unsigned long bsz = ~0ul;
    while (fgets(line, sizeof line, f)) {
        unsigned long s, e, o = 1; char pm[8] = {}, fi[512] = {};
        if (sscanf(line, "%lx-%lx %7s %lx %*s %*s %511s", &s, &e, pm, &o, fi) < 5) continue;
        if (pm[0] == 'r' && o == 0 && strstr(fi, "libunity.so") && e - s < bsz) { best = s; bsz = e - s; }
    }
    fclose(f); return best;
}
static addr_t resolve_pm(addr_t base, addr_t rva) {
    addr_t root = 0, a = 0, pm = 0, local = 0, b = 0;
    if (!rd(base + rva, root) || !ptr(root)) return 0;
    if (rd(root + 0x90, a) && ptr(a) && rd(a + 0x10, pm) && ptr(pm) && rd(pm + 0x70, local) && ptr(local)) return pm;
    if (rd(root + 0x58, a) && ptr(a) && rd(a + 0xB8, b) && ptr(b) && rd(b, pm) && ptr(pm) && rd(pm + 0x70, local) && ptr(local)) return pm;
    return 0;
}

int main(int argc, char** argv) {
    addr_t rva = argc > 1 ? (addr_t)strtoull(argv[1], nullptr, 0) : 0xc253168;
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    addr_t base = unity_base(pid); if (!base) { puts("no libunity"); return 4; }
    addr_t pm = resolve_pm(base, rva);
    printf("RVA=0x%llx base=0x%llx pm=0x%llx\n",
           (unsigned long long)rva, (unsigned long long)base, (unsigned long long)pm);
    if (!pm) { puts("chain broke at pm (not in match?)"); return 5; }

    // local player + its fields (PLAYER_TEAM 0x79, MOVEMENT 0x98, CAMERA 0xE8)
    addr_t local = 0; rd(pm + 0x70, local);
    uint8_t team = 255; rd(local + 0x79, team);
    addr_t mv = 0, cam = 0; rd(local + 0x98, mv); rd(local + 0xE8, cam);
    printf("local=0x%llx team=%u movement=0x%llx camera=0x%llx\n",
           (unsigned long long)local, team, (unsigned long long)mv, (unsigned long long)cam);
    // movement -> transform (0xB0) -> position (0x44 vec3)
    addr_t tr = 0; rd(mv + 0xB0, tr);
    float pos[3] = {0, 0, 0}; rd(tr + 0x44, pos[0]); rd(tr + 0x48, pos[1]); rd(tr + 0x4C, pos[2]);
    printf("transform=0x%llx pos=(%.2f, %.2f, %.2f)  [sane if not 0/huge]\n",
           (unsigned long long)tr, pos[0], pos[1], pos[2]);
    // camera view matrix (0xF0): print row0 to sanity-check
    float m[4] = {0}; for (int i = 0; i < 4; i++) rd(cam + 0xF0 + i * 4, m[i]);
    printf("cam matrix[0..3]=%.3f %.3f %.3f %.3f\n", m[0], m[1], m[2], m[3]);

    // player list: pm+PM_LIST(0x28) -> List<Player>; _items+0x10, _size+0x18
    addr_t list = 0; rd(pm + 0x28, list);
    int32_t size18 = -1, size20 = -1; rd(list + 0x18, size18); rd(list + 0x20, size20);
    addr_t items = 0; rd(list + 0x10, items);
    printf("list=0x%llx size@0x18=%d size@0x20=%d items=0x%llx\n",
           (unsigned long long)list, size18, size20, (unsigned long long)items);
    int cnt = (size18 > 0 && size18 < 64) ? size18 : (size20 > 0 && size20 < 64 ? size20 : 0);
    for (int i = 0; i < cnt && i < 12; i++) {
        addr_t pl = 0; rd(items + 0x20 + (addr_t)i * 8, pl);
        uint8_t t = 255; if (ptr(pl)) rd(pl + 0x79, t);
        printf("  player[%d]=0x%llx team=%u\n", i, (unsigned long long)pl, t);
    }
    return 0;
}

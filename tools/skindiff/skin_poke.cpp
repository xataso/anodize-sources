// Standoff2 held-weapon live poke (authorized local research on own device).
// Resolves the LOCAL held weapon (same chain as skin_probe) then loop-writes
// candidate skin/id fields for N seconds so the change is visible in-hand,
// and restores the originals on exit. Reversible by design.
//
// Build (NDK clang++ arm64, API 24+):
//   "$CC" -std=c++17 -O2 -static-libstdc++ tools/skindiff/skin_poke.cpp -o skin_poke
// Run (loop-write 8s):
//   skin_poke 8 0x130 0x530a800b 0x138 0x24897e10 0x13c 0x24897e11
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

using addr_t = uintptr_t;
static constexpr addr_t PLAYER_MANAGER = 0xAC5E190;
static constexpr addr_t PM_LOCAL = 0x70;
static int mem_fd = -1;

template <typename T> static bool read_mem(addr_t at, T& out) {
    return at > 0x10000 && pread(mem_fd, &out, sizeof out, (off_t)at) == (ssize_t)sizeof out;
}
static bool pointer(addr_t p) { return p > 0x10000 && p < 0x0000FFFFFFFFFFFFull; }

static pid_t find_pid(const char* pkg) {
    DIR* proc = opendir("/proc");
    if (!proc) return -1;
    pid_t found = -1;
    while (dirent* e = readdir(proc)) {
        char* end = nullptr; long v = strtol(e->d_name, &end, 10);
        if (end == e->d_name || *end) continue;
        char path[64], name[256] = {};
        snprintf(path, sizeof path, "/proc/%ld/cmdline", v);
        int fd = open(path, O_RDONLY); if (fd < 0) continue;
        ssize_t n = read(fd, name, sizeof name - 1); close(fd);
        if (n > 0 && strcmp(name, pkg) == 0) { found = (pid_t)v; break; }
    }
    closedir(proc); return found;
}
static addr_t unity_base(pid_t pid) {
    char path[64]; snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE* f = fopen(path, "r"); if (!f) return 0;
    char line[768]; addr_t best = 0; unsigned long best_size = ~0ul;
    while (fgets(line, sizeof line, f)) {
        unsigned long start = 0, end = 0, offset = 1;
        char perms[8] = {}, file[512] = {};
        int fields = sscanf(line, "%lx-%lx %7s %lx %*s %*s %511s", &start, &end, perms, &offset, file);
        if (fields == 5 && offset == 0 && end > start && perms[0] == 'r' &&
            strstr(file, "libunity.so") && end - start < best_size) { best = (addr_t)start; best_size = end - start; }
    }
    fclose(f); return best;
}
static addr_t player_manager(addr_t base) {
    addr_t root = 0, a = 0, b = 0, pm = 0, local = 0;
    if (!read_mem(base + PLAYER_MANAGER, root) || !pointer(root)) return 0;
    if (read_mem(root + 0x90, a) && pointer(a) && read_mem(a + 0x10, pm) &&
        pointer(pm) && read_mem(pm + PM_LOCAL, local) && pointer(local)) return pm;
    if (!read_mem(root + 0x58, a) || !pointer(a) || !read_mem(a + 0xB8, b) || !pointer(b) ||
        !read_mem(b, pm) || !pointer(pm) || !read_mem(pm + PM_LOCAL, local) || !pointer(local)) return 0;
    return pm;
}
static addr_t held_weapon(addr_t base, int& weapon_id) {
    addr_t pm = player_manager(base), local = 0, root = 0, weapon = 0, props = 0;
    if (!pm || !read_mem(pm + PM_LOCAL, local) || !pointer(local) ||
        !read_mem(local + 0x88, root) || !pointer(root) ||
        !read_mem(root + 0xA0, weapon) || !pointer(weapon) ||
        !read_mem(weapon + 0xA8, props) || !pointer(props)) return 0;
    weapon_id = -1; read_mem(props + 0x18, weapon_id);
    return weapon;
}

int main(int argc, char** argv) {
    if (argc < 5 || (argc % 2) != 1) {
        printf("usage: %s <seconds> <expect_wid|0> <off> <val> [<off> <val> ...]\n", argv[0]); return 1;
    }
    double seconds = atof(argv[1]);
    int expect_wid = (int)strtol(argv[2], nullptr, 0);
    int npairs = (argc - 3) / 2;
    addr_t offs[16]; uint32_t vals[16];
    for (int i = 0; i < npairs && i < 16; i++) {
        offs[i] = (addr_t)strtoull(argv[3 + 2*i], nullptr, 0);
        vals[i] = (uint32_t)strtoull(argv[4 + 2*i], nullptr, 0);
    }
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY);
    if (mem_fd < 0) { puts("cannot open mem (need root)"); return 3; }
    addr_t base = unity_base(pid);
    int weapon_id = -1;
    addr_t weapon = held_weapon(base, weapon_id);
    // Gate on the expected weapon: poll up to 25s so the user can switch to it.
    if (expect_wid > 0) {
        printf("waiting for weapon_id=%d (switch to it now)...\n", expect_wid);
        for (int t = 0; t < 2500 && weapon_id != expect_wid; t++) {
            usleep(10000); weapon = held_weapon(base, weapon_id);
        }
        if (weapon_id != expect_wid) { printf("timed out; last weapon_id=%d\n", weapon_id); return 4; }
    }
    if (!weapon) { puts("no held weapon (be in a match/range with a gun in hand)"); return 4; }
    printf("pid=%d base=%llx weapon=%llx weapon_id=%d\n",
           pid, (unsigned long long)base, (unsigned long long)weapon, weapon_id);
    uint32_t orig[16];
    for (int i = 0; i < npairs; i++) {
        read_mem(weapon + offs[i], orig[i]);
        printf("  +0x%03llx: orig=%#010x  write=%#010x\n",
               (unsigned long long)offs[i], orig[i], vals[i]);
    }
    int wfd = open(path, O_WRONLY);
    if (wfd < 0) { puts("cannot open mem for write"); return 5; }
    puts("writing... (look at your weapon)");
    long iters = (long)(seconds * 100);
    for (long t = 0; t < iters; t++) {
        int wid = -1; addr_t w = held_weapon(base, wid);
        if (w == weapon) for (int i = 0; i < npairs; i++) pwrite(wfd, &vals[i], 4, weapon + offs[i]);
        usleep(10000);
    }
    for (int i = 0; i < npairs; i++) pwrite(wfd, &orig[i], 4, weapon + offs[i]);
    close(wfd);
    puts("restored originals. done.");
    return 0;
}

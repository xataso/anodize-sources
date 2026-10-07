// Standoff2 held-weapon memory probe (authorized local research on own device).
// Dumps the local player's held-weapon object + its WeaponProperties so the
// skin/item-id field can be found by diffing default vs skinned snapshots.
// Read-only: opens /proc/pid/mem O_RDONLY, never writes.
//
// Build (from repo root, NDK clang++ for arm64, API 24+):
//   "$CC" -std=c++17 -O2 -static-libstdc++ tools/skin_probe.cpp -o skin_probe
// Push + run:
//   adb push skin_probe /data/local/tmp/
//   adb shell su -c 'chmod 755 /data/local/tmp/skin_probe && /data/local/tmp/skin_probe default'
// The arg is a label; raw dumps are written to /data/local/tmp/<label>_{weapon,props}.bin
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

using addr_t = uintptr_t;

// Mirrors esp.cpp exactly (0.39.2). Held-weapon chain proven by spray_worker.
static constexpr addr_t PLAYER_MANAGER = 0xAC5E190;
static constexpr addr_t PM_LOCAL = 0x70;

static int mem_fd = -1;

template <typename T>
static bool read_mem(addr_t at, T& out) {
    return at > 0x10000 && pread(mem_fd, &out, sizeof out, (off_t)at) == (ssize_t)sizeof out;
}
static bool pointer(addr_t p) { return p > 0x10000 && p < 0x0000FFFFFFFFFFFFull; }

static pid_t find_pid(const char* package_name) {
    DIR* proc = opendir("/proc");
    if (!proc) return -1;
    pid_t found = -1;
    while (dirent* e = readdir(proc)) {
        char* end = nullptr;
        long value = strtol(e->d_name, &end, 10);
        if (end == e->d_name || *end) continue;
        char path[64], name[256] = {};
        snprintf(path, sizeof path, "/proc/%ld/cmdline", value);
        int fd = open(path, O_RDONLY);
        if (fd < 0) continue;
        ssize_t n = read(fd, name, sizeof name - 1);
        close(fd);
        if (n > 0 && strcmp(name, package_name) == 0) { found = (pid_t)value; break; }
    }
    closedir(proc);
    return found;
}

static addr_t unity_base(pid_t pid) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE* f = fopen(path, "r");
    if (!f) return 0;
    char line[768];
    addr_t best = 0;
    unsigned long best_size = ~0ul;
    while (fgets(line, sizeof line, f)) {
        unsigned long start = 0, end = 0, offset = 1;
        char perms[8] = {}, file[512] = {};
        int fields = sscanf(line, "%lx-%lx %7s %lx %*s %*s %511s",
                            &start, &end, perms, &offset, file);
        if (fields == 5 && offset == 0 && end > start && perms[0] == 'r' &&
            strstr(file, "libunity.so") && end - start < best_size) {
            best = (addr_t)start;
            best_size = end - start;
        }
    }
    fclose(f);
    return best;
}

static addr_t player_manager(addr_t base) {
    addr_t root = 0, a = 0, b = 0, pm = 0, local = 0;
    if (!read_mem(base + PLAYER_MANAGER, root) || !pointer(root)) return 0;
    if (read_mem(root + 0x90, a) && pointer(a) && read_mem(a + 0x10, pm) &&
        pointer(pm) && read_mem(pm + PM_LOCAL, local) && pointer(local)) return pm;
    if (!read_mem(root + 0x58, a) || !pointer(a) || !read_mem(a + 0xB8, b) || !pointer(b) ||
        !read_mem(b, pm) || !pointer(pm) || !read_mem(pm + PM_LOCAL, local) || !pointer(local))
        return 0;
    return pm;
}

static void dump(const char* label, const char* kind, addr_t obj, size_t len) {
    unsigned char* buf = (unsigned char*)calloc(1, len);
    for (size_t off = 0; off < len; off += 8) read_mem(obj + off, *(uint64_t*)(buf + off));
    printf("=== %s (%s) @ %llx, %zu bytes ===\n", kind, label, (unsigned long long)obj, len);
    for (size_t r = 0; r < len; r += 16) {
        printf("+0x%03zx:", r);
        for (size_t c = 0; c < 16; c += 4) printf(" %08x", *(uint32_t*)(buf + r + c));
        printf("\n");
    }
    char path[128];
    snprintf(path, sizeof path, "/data/local/tmp/%s_%s.bin", label, kind);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0600);
    if (fd >= 0) { write(fd, buf, len); close(fd); printf("(raw -> %s)\n", path); }
    free(buf);
}

int main(int argc, char** argv) {
    const char* label = argc > 1 ? argv[1] : "snap";
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 1; }
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY);
    if (mem_fd < 0) { puts("cannot open /proc/pid/mem (need root)"); return 2; }
    addr_t base = unity_base(pid);
    addr_t pm = player_manager(base);
    addr_t local = 0, root = 0, weapon = 0, props = 0;
    int weapon_id = -1;
    if (!pm || !read_mem(pm + PM_LOCAL, local) || !pointer(local) ||
        !read_mem(local + 0x88, root) || !pointer(root) ||
        !read_mem(root + 0xA0, weapon) || !pointer(weapon) ||
        !read_mem(weapon + 0xA8, props) || !pointer(props)) {
        printf("chain broken: pid=%d base=%llx pm=%llx local=%llx root=%llx weapon=%llx props=%llx\n",
               pid, (unsigned long long)base, (unsigned long long)pm, (unsigned long long)local,
               (unsigned long long)root, (unsigned long long)weapon, (unsigned long long)props);
        puts("(need a weapon in hand; be in a match, not a menu)");
        return 3;
    }
    read_mem(props + 0x18, weapon_id);
    printf("pid=%d base=%llx weapon=%llx props=%llx weapon_id=%d\n",
           pid, (unsigned long long)base, (unsigned long long)weapon,
           (unsigned long long)props, weapon_id);
    dump(label, "weapon", weapon, 0x400);
    dump(label, "props", props, 0x100);
    return 0;
}

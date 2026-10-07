// Standoff2 remaster: full-memory pointer finder (authorized, own device).
// Given a target address T, find every 8-aligned slot in ANY readable region
// (incl. read-only / file-backed metadata, which backwalk skips) whose value
// == T. Used to locate an Il2CppClass by its name string: strfind gives the
// name C-string address; the slot pointing at it is klass.name -> klass base is
// a small fixed offset below. Prints slot addr + region so we can tell code/
// metadata (r-x / file-backed) from heap (rw anon).
// Build: "$CC" -std=c++17 -O2 -static-libstdc++ ptrfind.cpp -o ptrfind
// Run:   ptrfind 0x707079b0e0 [maxhits]
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

struct Reg { addr_t s, e; char perms[8]; char file[192]; };
static std::vector<Reg> regions(pid_t pid) {
    std::vector<Reg> v; char path[64]; snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE* f = fopen(path, "r"); if (!f) return v;
    char line[768];
    while (fgets(line, sizeof line, f)) {
        unsigned long s = 0, e = 0; char perms[8] = {}, file[192] = {};
        int n = sscanf(line, "%lx-%lx %7s %*s %*s %*s %191s", &s, &e, perms, file);
        if (n < 3) continue;
        if (perms[0] != 'r') continue;                    // readable only
        if (strstr(file, "/dev/")) continue;              // skip devices
        if (e - s > (512ull << 20)) continue;             // skip absurd maps
        Reg r; r.s = s; r.e = e; snprintf(r.perms, sizeof r.perms, "%s", perms);
        snprintf(r.file, sizeof r.file, "%s", file); v.push_back(r);
    }
    fclose(f); return v;
}

int main(int argc, char** argv) {
    if (argc < 2) { puts("usage: ptrfind 0xTARGET [maxhits]"); return 1; }
    addr_t T = (addr_t)strtoull(argv[1], nullptr, 0);
    int maxhits = argc > 2 ? atoi(argv[2]) : 40;
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    auto regs = regions(pid);
    printf("pid=%d regions=%zu  target=0x%llx\n", pid, regs.size(), (unsigned long long)T);
    std::vector<uint8_t> buf; int hits = 0;
    for (auto& r : regs) {
        size_t len = r.e - r.s; buf.resize(len);
        if (pread(mem_fd, buf.data(), len, (off_t)r.s) != (ssize_t)len) continue;
        for (size_t i = 0; i + 8 <= len; i += 8) {
            addr_t v; memcpy(&v, buf.data() + i, 8);
            if (v != T) continue;
            printf("  slot=0x%llx  %s  %s\n", (unsigned long long)(r.s + i),
                   r.perms, r.file[0] ? r.file : "[anon]");
            if (++hits >= maxhits) { puts("  ...(cap)"); return 0; }
        }
    }
    printf("=== %d slot(s) point at 0x%llx ===\n", hits, (unsigned long long)T);
    return 0;
}

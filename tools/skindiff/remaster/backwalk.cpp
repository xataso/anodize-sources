// Standoff2 remaster: pointer back-walk (authorized, own device). Given a known
// live address T (e.g. a player world-position float triple found by pos_scan),
// find every 8-aligned slot in heap + libunity.so data whose value points into
// [T-window, T] -- i.e. objects that CONTAIN or reference T. Report the holder,
// the field offset (T - holderbase), its klass if managed, and -- crucially --
// whether the holder slot lives inside libunity.so (a STATIC = chain anchor).
// Re-run with the holder base as the new T to climb toward PlayerManager.
//
// Build: "$CC" -std=c++17 -O2 -static-libstdc++ backwalk.cpp -o backwalk
// Run:   backwalk 0x6c30080004 [window=0x300]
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

struct Reg { addr_t s, e; bool unity; };
static std::vector<Reg> regions(pid_t pid, addr_t& ubase) {
    std::vector<Reg> v; ubase = 0; unsigned long bsz = ~0ul;
    char path[64]; snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE* f = fopen(path, "r"); if (!f) return v;
    char line[768];
    while (fgets(line, sizeof line, f)) {
        unsigned long s = 0, e = 0, o = 1; char perms[8] = {}, file[512] = {};
        if (sscanf(line, "%lx-%lx %7s %lx %*s %*s %511s", &s, &e, perms, &o, file) < 5) continue;
        bool unity = strstr(file, "libunity.so");
        if (unity && perms[0] == 'r' && o == 0 && e - s < bsz) { ubase = s; bsz = e - s; }
        if (perms[0] != 'r') continue;
        bool anon = !strchr(line, '/');
        if (unity && perms[2] != 'x') v.push_back({(addr_t)s, (addr_t)e, true});   // .so data (statics)
        else if (anon && perms[1] == 'w' && e - s <= (300ull << 20)) v.push_back({(addr_t)s, (addr_t)e, false}); // heap (incl. 256MB managed)
    }
    fclose(f); return v;
}

int main(int argc, char** argv) {
    if (argc < 2) { puts("usage: backwalk 0xTARGET [window]"); return 1; }
    addr_t T = (addr_t)strtoull(argv[1], nullptr, 0);
    addr_t win = argc > 2 ? (addr_t)strtoull(argv[2], nullptr, 0) : 0x300;
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    addr_t ubase = 0; auto regs = regions(pid, ubase);
    printf("T=0x%llx  window=0x%llx  libunity base=0x%llx  regions=%zu\n",
           (unsigned long long)T, (unsigned long long)win, (unsigned long long)ubase, regs.size());
    addr_t lo = (T > win) ? T - win : 0;

    std::vector<uint8_t> buf; int hits = 0;
    for (auto& r : regs) {
        size_t len = r.e - r.s; buf.resize(len);
        if (pread(mem_fd, buf.data(), len, (off_t)r.s) != (ssize_t)len) continue;
        for (size_t i = 0; i + 8 <= len; i += 8) {
            addr_t v; memcpy(&v, buf.data() + i, 8);
            if (v < lo || v > T) continue;                 // points into [T-win, T]
            addr_t A = r.s + i, B = v, off = T - B;
            addr_t klass = 0; bool managed = rd(B, klass) && ptr(klass);
            addr_t kk = 0; managed = managed && rd(klass, kk) && ptr(kk);
            if (r.unity)
                printf("  [STATIC] libunity+0x%llx  -> holder=0x%llx +0x%llx%s\n",
                       (unsigned long long)(A - ubase), (unsigned long long)B,
                       (unsigned long long)off, managed ? " (managed obj)" : "");
            else
                printf("  0x%llx -> holder=0x%llx +0x%llx  %s\n",
                       (unsigned long long)A, (unsigned long long)B, (unsigned long long)off,
                       managed ? "klass" : "raw");
            if (managed) printf("           klass=0x%llx\n", (unsigned long long)klass);
            if (++hits >= 120) { puts("  ...(120 cap)"); goto done; }
        }
    }
done:
    printf("=== %d referrer(s) ===\n", hits);
    if (!hits) puts("no referrers: target may be inside a value-type array (raise window) or moved.");
    return 0;
}

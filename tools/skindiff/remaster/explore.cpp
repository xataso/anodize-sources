// Standoff2 remaster: struct explorer (authorized, own device). Given an anchor
// RVA, resolve pm/local and dump their first bytes annotated (pointer? managed
// object? float pair?) so shifted ESP field offsets can be read off by eye.
// Build: "$CC" -std=c++17 -O2 -static-libstdc++ explore.cpp -o explore
// Run (in a match): explore 0xc253168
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
static void dump(const char* tag, addr_t obj, int limit) {
    printf("--- %s = 0x%llx ---\n", tag, (unsigned long long)obj);
    for (int off = 0; off < limit; off += 8) {
        addr_t v = 0; if (!rd(obj + off, v)) { printf("+0x%03x  <unreadable>\n", off); continue; }
        char note[96] = "";
        if (ptr(v)) {
            addr_t klass = 0;
            if (rd(v, klass) && ptr(klass)) snprintf(note, sizeof note, "PTR->obj klass=0x%llx", (unsigned long long)klass);
            else snprintf(note, sizeof note, "PTR");
        } else {
            float f0, f1; memcpy(&f0, (char*)&v, 4); memcpy(&f1, (char*)&v + 4, 4);
            int32_t lo = (int32_t)(v & 0xffffffff);
            if ((f0 > -1e5f && f0 < 1e5f && f0 != 0) || (lo > -1000 && lo < 100000))
                snprintf(note, sizeof note, "int=%d  f=(%.2f, %.2f)", lo, f0, f1);
        }
        printf("+0x%03x  0x%016llx  %s\n", off, (unsigned long long)v, note);
    }
}
int main(int argc, char** argv) {
    // raw mode: explore raw 0xABSADDR [limit]  -> dump an absolute heap address directly
    bool raw = argc > 2 && !strcmp(argv[1], "raw");
    addr_t rva = (!raw && argc > 1) ? (addr_t)strtoull(argv[1], nullptr, 0) : 0xc253168;
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    if (raw) {
        addr_t a = (addr_t)strtoull(argv[2], nullptr, 0);
        int lim = argc > 3 ? (int)strtoul(argv[3], nullptr, 0) : 0x100;
        dump("raw", a, lim);
        return 0;
    }
    addr_t base = unity_base(pid); addr_t pm = resolve_pm(base, rva);
    printf("RVA=0x%llx base=0x%llx pm=0x%llx\n", (unsigned long long)rva, (unsigned long long)base, (unsigned long long)pm);
    if (!pm) { puts("chain broke (in a match with a gun?)"); return 5; }
    addr_t local = 0; rd(pm + 0x70, local);
    dump("pm", pm, 0x100);
    dump("local", local, 0x120);
    return 0;
}

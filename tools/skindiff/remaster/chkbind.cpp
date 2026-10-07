// Standoff2 remaster: identify CharacterBindings among match-only composite
// klasses (authorized, own dev). Reads fp_match.txt; for each klass line with
// count in [lo,hi], takes the example object and reads the klass of each of the
// 12 arm64 ref fields (0x10..0x68). CharacterBindings signature: 3 renderers
// share a klass (fields @0x28/0x30/0x38) AND 2 materials share a klass
// (@0x40/0x48). Auto-flags matches; prints the 12 field-klasses for eyeballing.
// Build: "$CC" -std=c++17 -O2 -static-libstdc++ chkbind.cpp -o chkbind
// Run:   chkbind [lo=5] [hi=14]
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

using addr_t = uintptr_t;
static int mem_fd = -1;
static bool in_band(addr_t v) { return v >= 0x7000000000ULL && v < 0x7100000000ULL; }
static bool rd(addr_t a, addr_t& o) { return pread(mem_fd, &o, 8, (off_t)a) == 8; }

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
    int lo = argc > 1 ? atoi(argv[1]) : 5;
    int hi = argc > 2 ? atoi(argv[2]) : 14;
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    FILE* f = fopen("/data/local/tmp/fp_match.txt", "r");
    if (!f) { puts("no fp_match.txt"); return 4; }
    char line[256]; int flagged = 0;
    while (fgets(line, sizeof line, f)) {
        addr_t klass = 0, eg = 0; int count = 0;
        if (sscanf(line, "klass=0x%llx count=%d eg=0x%llx",
                   (unsigned long long*)&klass, &count, (unsigned long long*)&eg) != 3) continue;
        if (count < lo || count > hi) continue;
        addr_t fk[12] = {};
        for (int j = 0; j < 12; j++) { addr_t v; if (rd(eg + 0x10 + 8*j, v) && in_band(v)) rd(v, fk[j]); }
        bool rend = fk[3] && fk[3] == fk[4] && fk[4] == fk[5];    // 3 renderers same klass
        bool mat  = fk[6] && fk[6] == fk[7];                      // 2 materials same klass
        if (rend && mat) {
            flagged++;
            printf(">>> CharacterBindings? klass=0x%llx count=%d eg=0x%llx  rendK=0x%llx matK=0x%llx\n",
                   (unsigned long long)klass, count, (unsigned long long)eg,
                   (unsigned long long)fk[3], (unsigned long long)fk[6]);
            for (int j = 0; j < 12; j++) printf("    f%-2d @0x%02x  klass=0x%llx\n",
                   j, 0x10 + 8*j, (unsigned long long)fk[j]);
        }
    }
    fclose(f);
    printf("=== %d candidate(s) matched CharacterBindings shape (3 rend + 2 mat) ===\n", flagged);
    return 0;
}

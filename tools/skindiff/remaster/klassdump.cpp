// Standoff2 remaster: Il2CppClass raw diagnostic (authorized, own device, READ-ONLY).
// names.cpp showed name@+0x10 resolves for a FEW klasses (Axlebolt.NetCode.Serialization,
// mscorlib) but '?' for the 153-len net-object tables. Three possibilities: (a) name string
// XOR/encrypted, (b) wrong field offset in this il2cpp fork, (c) my readable() gate failing.
// This dumps klass[0..0x48] + 64 raw bytes at the +0x10 and +0x18 pointer targets so we can
// SEE which it is. Positive controls (resolved klasses) vs net-object klasses side by side.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ klassdump.cpp -o klassdump
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
using addr_t = uintptr_t; using ull = unsigned long long;
static int mem_fd = -1;
static addr_t g_lo = 0x7000000000ULL, g_hi = 0x8000000000ULL;
static bool in_band(addr_t v){ return v >= g_lo && v < g_hi; }
static std::vector<std::pair<addr_t,addr_t>> g_rd;
static bool readable(addr_t a, size_t n){ for (auto& p:g_rd) if (a>=p.first && a+n<=p.second) return true; return false; }
static bool Rd(addr_t a, void* dst, size_t n){ return readable(a,n) && pread(mem_fd,dst,n,(off_t)a)==(ssize_t)n; }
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
static void hexdump(const char* tag, addr_t a) {           // 64 raw bytes at a target ptr: hex + ascii
    printf("    %s @0x%llx: ", tag, (ull)a);
    if (!a) { printf("(null)\n"); return; }
    uint8_t b[64]={}; if (!Rd(a,b,64)) { printf("(UNREADABLE / not in any r-- range)\n"); return; }
    printf("\n      hex:");
    for (int i=0;i<32;i++) printf("%s%02x", (i%16==0&&i)?"\n          ":" ", b[i]);
    printf("\n      asc: ");
    for (int i=0;i<32;i++){ unsigned char c=b[i]; putchar((c>=0x20&&c<0x7e)?c:'.'); }
    printf("\n");
}
int main(int argc, char** argv) {
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char p[64]; snprintf(p, sizeof p, "/proc/%d/mem", pid);
    mem_fd = open(p, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
    FILE* f = fopen(mp, "r"); char line[1024];
    while (f && fgets(line, sizeof line, f)) {
        unsigned long s=0,e=0; char perms[8]={};
        if (sscanf(line,"%lx-%lx %7s",&s,&e,perms)<3) continue;
        if (perms[0]=='r') g_rd.push_back({(addr_t)s,(addr_t)e});
    }
    if (f) fclose(f);
    printf("pid=%d readable ranges=%zu\n", pid, g_rd.size());

    // addresses from argv (hex) so it survives relaunch/ASLR; else a stale default set
    std::vector<addr_t> targets;
    for (int i=1;i<argc;i++) targets.push_back((addr_t)strtoull(argv[i],nullptr,16));
    if (targets.empty()) targets = { 0x79f1813610, 0x79f060b4d0, 0x79f060a828 };
    for (size_t t=0;t<targets.size();t++) {
        addr_t k = targets[t];
        printf("\n=== klass 0x%llx ===\n", (ull)k);
        for (int off=0; off<=0x48; off+=8) {
            addr_t v=0; if (!Rd(k+off,&v,8)) { printf("  +0x%02x UNREADABLE\n", off); continue; }
            // peek: is v a readable ptr to ascii?
            char pv[24]={}; bool asc=false;
            if (v && Rd(v,pv,16)) { asc=true; for (int i=0;i<15&&pv[i];i++){ unsigned char c=pv[i]; if(c<0x20||c>0x7e){asc=false;break;} } }
            printf("  +0x%02x 0x%016llx%s%s%s\n", off, (ull)v,
                   in_band(v)?"  [band]":"", asc?"  ascii=\"":"", asc?pv:"");
        }
        addr_t namep=0, nsp=0; Rd(k+0x10,&namep,8); Rd(k+0x18,&nsp,8);
        hexdump("name(+0x10)->", namep);
        hexdump("ns  (+0x18)->", nsp);
    }
    return 0;
}

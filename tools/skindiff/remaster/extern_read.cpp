// anodize remaster: fully-external game-memory reader core (authorized, own device, READ-ONLY).
// Recovered from the standof.sh ESP (ARM64 PIE, external root overlay). This is the NON-obfuscated
// plumbing: pid find + libunity.so base + process_vm_readv primitive + the il2cpp static anchors.
// The per-entity field offsets (team/hp/pos) live behind that binary's control-flow obfuscation,
// so they are TODO here -> fill from YOUR libunity.so (strfind.cpp / an Il2CppDumper run), because
// the anchors below are version-locked to the .sh's build.
// Build (device): "$CXX" -std=c++17 -O2 -static-libstdc++ extern_read.cpp -o extern_read
// Self-check (host): c++ -DSELFTEST -std=c++17 extern_read.cpp -o t && ./t
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
using addr_t = uint64_t;

static int   g_pid  = -1;
static addr_t g_base = 0;   // libunity.so load base

// --- maps base: robust = lowest start among mappings whose path ends with soname.
// (standof.sh instead picks the r-x segment at file-offset 0x0535b000 and does base = start-0x0535F000;
//  that's its build-specific way to reach the ELF base. Lowest-mapping is portable, same result.)
static addr_t module_base_file(const char* mapspath, const char* soname) {
    FILE* f = fopen(mapspath, "r"); if (!f) return 0;
    char line[1024]; addr_t best = 0;
    while (fgets(line, sizeof line, f)) {
        if (!strstr(line, soname)) continue;
        addr_t s=0,e=0; char perms[8]={}, off[32]={};
        if (sscanf(line, "%llx-%llx %7s %31s", (unsigned long long*)&s,
                   (unsigned long long*)&e, perms, off) < 4) continue;
        if (!best || s < best) best = s;        // lowest mapping of the file = base
    }
    fclose(f); return best;
}
static addr_t module_base(int pid, const char* soname) {
    char p[64]; snprintf(p, sizeof p, "/proc/%d/maps", pid);
    return module_base_file(p, soname);
}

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

// --- W2S probe (shared, pure): is a block of 16 floats a plausible camera view/proj matrix?
// Heuristic only -> the real validator is your eyeball on the printed 4x4. ponytail: cheap flag,
// not a true classifier (16 bounded floats is weak evidence); upgrade = verify vs a known pose.
static bool finite_f(float f){ return f==f && f<3.0e38f && f>-3.0e38f; }
static int matrix_score(const float m[16]){
    bool anynz=false;
    for(int i=0;i<16;i++){ if(!finite_f(m[i])||m[i]<-1e5f||m[i]>1e5f) return 0; if(m[i]!=0.f) anynz=true; }
    if(!anynz) return 0;
    int s=1;
    if(m[15]==1.0f) s++;                                   // homogeneous tail (view matrix)
    if(m[3]==0.f&&m[7]==0.f&&m[11]==0.f) s++;              // last col ~0 (row-major transform)
    if(m[12]==0.f&&m[13]==0.f&&m[14]==0.f) s++;            // last row ~0 (col-major transform)
    return s;
}
static void dump_mat(const char* tag, const float m[16]){
    printf("    %s score=%d\n", tag, matrix_score(m));
    for(int r=0;r<4;r++) printf("      % 11.4f % 11.4f % 11.4f % 11.4f\n",
                                m[r*4],m[r*4+1],m[r*4+2],m[r*4+3]);
}
static addr_t g_lo=0x7000000000ULL, g_hi=0x8000000000ULL;   // pointer band (il2cpp heap/code)
static bool in_band(addr_t v){ return v>=g_lo && v<g_hi; }

#ifndef SELFTEST
#include <sys/uio.h>
#include <sys/syscall.h>
// recovered read primitive: syscall(270, pid, local_iov, 1, remote_iov, 1, 0).
// (standof.sh uses exactly this. pread(/proc/pid/mem) is an equivalent fallback if a kernel blocks it.)
static bool rd(addr_t remote, void* dst, size_t n) {
    iovec l{dst, n}, r{(void*)remote, n};
    return (size_t)syscall(SYS_process_vm_readv, g_pid, &l, 1, &r, 1, 0) == n;
}
template<class T> static T R(addr_t a){ T v{}; rd(a, &v, sizeof v); return v; }

// il2cpp STATIC anchors recovered from the .sh (g_base-relative). VERSION-LOCKED to its libunity.so.
// Each is a static field the ESP reads at init; the obfuscated body (0xb12c) consumes them. Which is
// camera vs entity-list vs local-player is NOT labeled in that binary -> confirm against YOUR build.
static const addr_t ANCHORS[] = { 0x0C202058, 0x0C2062E0, 0x0C2031A8, 0x0C470C00 };

// TODO(offsets): entity-list root -> count -> per-entity {team, hp, pos(float3)} stride, and the
// camera view-proj for world->screen. These are behind b12c's control-flow obfuscation; recover them
// from your installed libunity.so (strfind.cpp names -> Il2CppDumper/field walk), do NOT lift from .sh.

// probe one anchor: the static may itself hold a matrix, or point to a camera object holding one.
static void probe_anchor(addr_t off){
    addr_t a = g_base + off, ptr = R<addr_t>(a);
    printf("  anchor +0x%08llx @0x%llx -> 0x%llx%s\n",
           (unsigned long long)off, (unsigned long long)a,
           (unsigned long long)ptr, in_band(ptr)?"  [band]":"");
    float m[16];
    if (rd(a, m, 64) && matrix_score(m))                 dump_mat("@field  ", m);  // field IS a matrix?
    if (in_band(ptr)) for (int o=0;o<=0x160;o+=4)         // or camera->matrix at a small offset
        if (rd(ptr+o, m, 64) && matrix_score(m)>=3){ printf("    +0x%x of *anchor:\n",o); dump_mat("@camera ", m); break; }
}

int main() {
    g_pid = find_pid("com.axlebolt.standoff2");
    if (g_pid <= 0) { puts("game not running"); return 2; }
    g_base = module_base(g_pid, "libunity.so");
    if (!g_base) { puts("libunity.so base not found (need root?)"); return 3; }
    printf("pid=%d  libunity.so base=0x%llx\n", g_pid, (unsigned long long)g_base);
    for (size_t i = 0; i < sizeof ANCHORS/sizeof *ANCHORS; i++) probe_anchor(ANCHORS[i]);
    return 0;   // frame loop (newframe->walk->render @62fps) lands here once offsets are filled
}
#else
#include <cassert>
int main() {   // host self-check: module_base_file picks the LOWEST mapping of the soname
    const char* mp = "._em.tmp";
    FILE* w = fopen(mp, "w");
    fputs("7a10000000-7a10001000 r--p 00000000 fd:00 1 /x/libunity.so\n"
          "7a0f000000-7a0f010000 r-xp 00001000 fd:00 1 /x/libunity.so\n"
          "7a20000000-7a20001000 r--p 00000000 fd:00 2 /x/libother.so\n", w);
    fclose(w);
    addr_t b = module_base_file(mp, "libunity.so");
    remove(mp);
    assert(b == 0x7a0f000000ULL);   // lowest libunity mapping, not libother, not the higher one

    float view[16]={ 1,0,0,0, 0,1,0,0, 0,0,1,0, 5,2,9,1 };   // plausible camera view (m15=1)
    assert(matrix_score(view) >= 2);
    float junk[16]; for(int i=0;i<16;i++) junk[i]=1e20f;     // uninit-style out-of-range floats
    assert(matrix_score(junk) == 0);                         // magnitude gate rejects them
    puts("ok");
    return 0;
}
#endif

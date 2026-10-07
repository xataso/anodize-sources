// Standoff2 remaster: live il2cpp class-NAME resolver (authorized, own device, READ-ONLY).
// Metadata is header-obfuscated + absent on disk, so no Il2CppDumper. But each managed object's
// +0x0 is its Il2CppClass*, and Il2CppClass carries plaintext `const char* name @ +0x10` and
// `namespace @ +0x18` (il2cpp v24-31, arm64). So we can NAME every live object class without the
// metadata file: find uniform-klass szarrays (net-object collections), then print each element
// class's real name. That tells us which array is the player/entity set directly.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ names.cpp -o names
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <algorithm>
#include <map>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
using addr_t = uintptr_t; using ull = unsigned long long;
static int mem_fd = -1;
static addr_t g_lo = 0x7000000000ULL, g_hi = 0x8000000000ULL;
static bool in_band(addr_t v){ return v >= g_lo && v < g_hi; }
static std::vector<std::pair<addr_t,addr_t>> g_rd;                 // readable ranges (for pread validity)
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
// read a C string at the char* stored in klass+off; return true if printable ascii
static bool klass_str(addr_t klass, int off, char* out, size_t cap) {
    addr_t sp; if (!Rd(klass+off,&sp,8) || !sp) return false;
    char tmp[128]={}; if (!Rd(sp,tmp,sizeof tmp-1)) return false;
    size_t i=0; for (; i<cap-1 && tmp[i]; i++){ unsigned char c=tmp[i]; if (c<0x20||c>0x7e) return false; out[i]=tmp[i]; }
    out[i]=0; return i>0;
}
struct RB { addr_t s,e; std::vector<uint8_t> b; };
static std::vector<RB> mem;
static bool RN(addr_t a, void* dst, size_t n){
    int lo=0,hi=(int)mem.size()-1;
    while(lo<=hi){int m=(lo+hi)/2; if(a<mem[m].s)hi=m-1; else if(a>=mem[m].e)lo=m+1;
        else{ if(a+n>mem[m].e) return false; memcpy(dst,mem[m].b.data()+(a-mem[m].s),n); return true; }}
    return false;
}
static bool R(addr_t a, addr_t& o){ return RN(a,&o,8); }
struct KI { int arrays; uint32_t exLen; addr_t exArr; };
int main() {
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char p[64]; snprintf(p, sizeof p, "/proc/%d/mem", pid);
    mem_fd = open(p, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
    FILE* f = fopen(mp, "r"); char line[1024]; addr_t lo=~0ULL, hi=0;
    while (f && fgets(line, sizeof line, f)) {
        unsigned long s=0,e=0; char perms[8]={}, rest[900]={};
        if (sscanf(line,"%lx-%lx %7s %*s %*s %*s %899[^\n]",&s,&e,perms,rest)<3) continue;
        if (perms[0]=='r') g_rd.push_back({(addr_t)s,(addr_t)e});                      // any readable -> pread target
        if (perms[0]!='r'||perms[1]!='w'||strchr(rest,'/')||rest[0]=='[') continue;    // scan set: rw plain-anon
        if (s<0x7000000000ULL||s>=0x8000000000ULL) continue;
        if (e-s<0x1000||e-s>(300ull<<20)) continue;
        RB r; r.s=s; r.e=e; r.b.resize(e-s);
        if (pread(mem_fd,r.b.data(),e-s,(off_t)s)==(ssize_t)(e-s)){ if(s<lo)lo=s; if(e>hi)hi=e; mem.push_back(std::move(r)); }
    }
    if (f) fclose(f);
    if (!mem.empty()){ g_lo=lo; g_hi=hi; }
    std::sort(mem.begin(),mem.end(),[](const RB&a,const RB&b){return a.s<b.s;});
    size_t total=0; for (auto&r:mem) total+=r.e-r.s;
    printf("pid=%d scan=%zu regions (%.0f MB), readable ranges=%zu\n", pid, mem.size(), total/1048576.0, g_rd.size());

    // find uniform-klass pointer szarrays; tally distinct element klasses
    std::map<addr_t,KI> klass;
    for (auto& r : mem)
        for (size_t i=0;i+0x20<=r.b.size(); i+=8) {
            addr_t K,bnd,len;
            memcpy(&K,r.b.data()+i,8);        if(!in_band(K)) continue;
            addr_t kk; if(!R(K,kk)||!in_band(kk)) continue;
            memcpy(&bnd,r.b.data()+i+0x10,8); if(bnd!=0) continue;
            memcpy(&len,r.b.data()+i+0x18,8); if(len<2||len>256) continue;
            addr_t A=r.s+i, Ke=0; bool uni=true;
            for (uint32_t j=0;j<len;j++){ addr_t e,ek;
                if(!R(A+0x20+8*j,e)||!in_band(e)){uni=false;break;}
                if(!R(e,ek)||!in_band(ek)){uni=false;break;}
                if(j==0)Ke=ek; else if(ek!=Ke){uni=false;break;} }
            if(!uni) continue;
            auto& ki=klass[Ke]; ki.arrays++; if(len>ki.exLen){ki.exLen=(uint32_t)len; ki.exArr=A;}
        }
    printf("=== %zu distinct element-klasses across uniform szarrays ===\n", klass.size());
    std::vector<std::pair<addr_t,KI>> v(klass.begin(),klass.end());
    std::sort(v.begin(),v.end(),[](auto&a,auto&b){return a.second.arrays>b.second.arrays;});
    for (auto& kv : v) {
        char nm[96]="?", ns[96]="";
        klass_str(kv.first,0x10,nm,sizeof nm); klass_str(kv.first,0x18,ns,sizeof ns);
        printf("klass=0x%llx  arrays=%-4d exLen=%-4u  %s%s%s  (arr=0x%llx)\n",
               (ull)kv.first, kv.second.arrays, kv.second.exLen,
               ns[0]?ns:"", ns[0]?".":"", nm, (ull)kv.second.exArr);
    }
    return 0;
}

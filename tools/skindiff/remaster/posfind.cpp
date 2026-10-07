// posfind.cpp — resolve the Remaster position klass each launch by STATIC signature (no motion, no RVA).
// READ-ONLY. The position store = a klass with ~2..24 live instances that each carry a groundish Vec3 at
// +0x10 AND a small team byte in {1,2} at +0x34 (confirmed layout from posverify). Scans every klass that
// backs 2..64 objects, scores by (#instances with cleanpos@0x10 && team@0x34 in 1..2, distinct xz), ranks.
// Build: "$CXX" --target=aarch64-linux-android29 -std=c++17 -O2 -static-libstdc++ posfind.cpp -o posfind
// Run:   posfind            (works standing still; just be IN a populated match)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <unordered_map>
#include <map>
#include <algorithm>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
using addr_t = uintptr_t; using ull = unsigned long long;
static int mem_fd=-1; static addr_t g_lo=0x7000000000ULL,g_hi=0x8000000000ULL;
static bool in_band(addr_t v){ return v>=g_lo&&v<g_hi; }
struct RB{ addr_t s,e; std::vector<uint8_t> b; };
static std::vector<RB> mem;
static const uint8_t* pat(addr_t a,size_t n){ int lo=0,hi=(int)mem.size()-1;
    while(lo<=hi){ int m=(lo+hi)/2; if(a<mem[m].s) hi=m-1; else if(a>=mem[m].e) lo=m+1;
        else { if(a+n>mem[m].e) return nullptr; return mem[m].b.data()+(a-mem[m].s); } } return nullptr; }
static pid_t find_pid(const char* pkg){ DIR* d=opendir("/proc"); if(!d) return -1; pid_t f=-1;
    while(dirent* e=readdir(d)){ char* z; long v=strtol(e->d_name,&z,10); if(z==e->d_name||*z) continue;
        char p[64],n[256]={}; snprintf(p,sizeof p,"/proc/%ld/cmdline",v);
        int fd=open(p,O_RDONLY); if(fd<0) continue; ssize_t k=read(fd,n,sizeof n-1); close(fd);
        if(k>0&&!strcmp(n,pkg)){ f=(pid_t)v; break; } } closedir(d); return f; }
static bool cleanpos(const float* v){ for(int i=0;i<3;i++) if(!std::isfinite(v[i])) return false;
    if(fabsf(v[0])>2000||fabsf(v[2])>2000) return false; if(v[1]<-15||v[1]>40) return false;
    return fabsf(v[0])+fabsf(v[2])>1.0f; }

int main(){
    pid_t pid=find_pid("com.axlebolt.standoff2"); if(pid<=0){ puts("game not running"); return 2; }
    char p[64]; snprintf(p,sizeof p,"/proc/%d/mem",pid); mem_fd=open(p,O_RDONLY); if(mem_fd<0){ puts("need root"); return 3; }
    char mp[64]; snprintf(mp,sizeof mp,"/proc/%d/maps",pid); FILE* f=fopen(mp,"r"); char line[768]; addr_t lo=~0ULL,hi=0;
    while(f&&fgets(line,sizeof line,f)){ unsigned long s=0,e=0; char pm[8]={};
        if(sscanf(line,"%lx-%lx %7s",&s,&e,pm)!=3) continue;
        if(pm[0]!='r'||pm[1]!='w'||strchr(line,'/')||strchr(line,'[')) continue;
        if(s<0x7000000000ULL||s>=0x8000000000ULL) continue; if(e-s<0x1000||e-s>(300ull<<20)) continue;
        RB r; r.s=s; r.e=e; r.b.resize(e-s);
        if(pread(mem_fd,r.b.data(),e-s,(off_t)s)==(ssize_t)(e-s)){ if(s<lo)lo=s; if(e>hi)hi=e; mem.push_back(std::move(r)); } }
    if(f) fclose(f); if(hi){ g_lo=lo; g_hi=hi; }
    std::sort(mem.begin(),mem.end(),[](const RB&a,const RB&b){ return a.s<b.s; });

    // Filter FIRST by the rare player signature (cleanpos@0x10 + team@0x34 in {1,2}), then group by klass.
    // (Grouping every in-band klass ptr OOM-kills on a 300MB heap; the signature is rare so this stays tiny.)
    std::unordered_map<addr_t,std::vector<addr_t>> inst;
    for(auto& r:mem){ const uint8_t* B=r.b.data(); size_t n=r.b.size();
        for(size_t i=0;i+0x40<=n;i+=8){ float v[3]; memcpy(v,B+i+0x10,12); if(!cleanpos(v)) continue;
            uint8_t t=B[i+0x34]; if(t!=1&&t!=2) continue;
            addr_t K; memcpy(&K,B+i,8); if(!in_band(K)) continue;
            addr_t kk; auto pk=pat(K,8); if(!pk) continue; memcpy(&kk,pk,8); if(!in_band(kk)) continue;
            auto& e=inst[K]; if(e.size()<64) e.push_back(r.s+i); } }
    printf("pid=%d regions=%zu band=0x%llx-0x%llx player-like klasses=%zu\n",pid,mem.size(),(ull)g_lo,(ull)g_hi,inst.size());

    // score each klass by live pos@0x10 + team@0x34 in {1,2}
    struct Sc{ addr_t klass; int live,t1,t2; };
    std::vector<Sc> scored;
    for(auto& kv:inst){ if(kv.second.size()<2) continue; int live=0,t1=0,t2=0;
        std::map<std::pair<int,int>,int> xz;
        for(addr_t a:kv.second){ auto pp=pat(a+0x10,12); if(!pp) continue; float v[3]; memcpy(v,pp,12);
            if(!cleanpos(v)) continue; auto tk=pat(a+0x34,1); uint8_t t=tk?*tk:255;
            xz[{(int)lroundf(v[0]),(int)lroundf(v[2])}]=1; live++; if(t==1)t1++; else if(t==2)t2++; }
        if(live>=2&&(int)xz.size()>=2&&(t1+t2)>=2) scored.push_back({kv.first,live,t1,t2}); }
    std::sort(scored.begin(),scored.end(),[](const Sc&a,const Sc&b){ return (a.t1+a.t2)>(b.t1+b.t2); });
    printf("=== position-klass candidates (live pos@0x10 + team@0x34) ===\n");
    int shown=0;
    for(auto& s:scored){ printf("klass=0x%llx  live=%d team1=%d team2=%d\n",(ull)s.klass,s.live,s.t1,s.t2);
        for(size_t j=0;j<inst[s.klass].size()&&j<16;j++){ auto pp=pat(inst[s.klass][j]+0x10,12); if(!pp) continue;
            float v[3]; memcpy(v,pp,12); if(!cleanpos(v)) continue; auto tk=pat(inst[s.klass][j]+0x34,1);
            printf("   @0x%llx (%.1f,%.1f,%.1f) team=%u\n",(ull)inst[s.klass][j],v[0],v[1],v[2],tk?*tk:255); }
        if(++shown>=4) break; }
    if(scored.empty()) puts("no candidate -> not in a populated match, or team not @0x34 this build");
    return 0;
}

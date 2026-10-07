// smooth.cpp — decisive Remaster player-position finder via TWO-INTERVAL smooth motion. READ-ONLY.
// Kills the noise that fooled move-diff: single-float counters (ramp 70+/interval), recycled pool slots
// (teleport 30-40m), 2D radar planes (constant Y). Harvests every all-3-axes groundish Vec3, then keeps
// only addresses that moved a WALK distance (0.3..12m) on BOTH intervals t0->t1 AND t1->t2 and kept going
// roughly forward. Survivors = real walking entities (local player + moving enemies + maybe bones). For each
// it best-effort recovers the containing object's klass+posoff (backward scan for a klass ptr), then ranks
// (klass,posoff) by survivor count = the per-player transform store to enumerate for the ESP.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ smooth.cpp -o smooth
// Run:   smooth [seg_sleep=4]      (a player must WALK continuously through the whole 2*seg window)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <map>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
using addr_t = uintptr_t; using ull = unsigned long long;
static int mem_fd=-1; static addr_t g_lo=0x7000000000ULL,g_hi=0x8000000000ULL;
static bool in_band(addr_t v){ return v>=g_lo&&v<g_hi; }
static bool LR(addr_t a,void* d,size_t n){ return pread(mem_fd,d,n,(off_t)a)==(ssize_t)n; }
static pid_t find_pid(const char* pkg){
    DIR* d=opendir("/proc"); if(!d) return -1; pid_t f=-1;
    while(dirent* e=readdir(d)){ char* z; long v=strtol(e->d_name,&z,10); if(z==e->d_name||*z) continue;
        char p[64],n[256]={}; snprintf(p,sizeof p,"/proc/%ld/cmdline",v);
        int fd=open(p,O_RDONLY); if(fd<0) continue; ssize_t k=read(fd,n,sizeof n-1); close(fd);
        if(k>0&&!strcmp(n,pkg)){ f=(pid_t)v; break; } } closedir(d); return f;
}
struct RB{ addr_t s,e; std::vector<uint8_t> b; };
static std::vector<RB> mem;
static const uint8_t* pat(addr_t a,size_t n){ int lo=0,hi=(int)mem.size()-1;
    while(lo<=hi){ int m=(lo+hi)/2; if(a<mem[m].s) hi=m-1; else if(a>=mem[m].e) lo=m+1;
        else { if(a+n>mem[m].e) return nullptr; return mem[m].b.data()+(a-mem[m].s); } } return nullptr; }
// true 3D-ish ground pos: all three axes meaningful (rejects (v,0,0) counters and (0,0,v) 1D lanes)
static bool pos3(const float* v){
    for(int i=0;i<3;i++) if(!std::isfinite(v[i])) return false;
    if(fabsf(v[0])>2000||fabsf(v[2])>2000) return false; if(v[1]<-50||v[1]>200) return false;
    return fabsf(v[0])>0.5f && fabsf(v[2])>0.5f;
}
int main(int argc,char** argv){
    int sl=argc>1?atoi(argv[1]):4;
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

    // harvest every all-3-axes groundish Vec3 (t0 straight from the in-RAM snapshot)
    struct C{ addr_t a; float p[9]; };   // p0,p1,p2 triples
    std::vector<C> cs;
    for(auto& r:mem) for(size_t i=0;i+12<=r.b.size();i+=4){ float v[3]; memcpy(v,r.b.data()+i,12);
        if(pos3(v)){ C c; c.a=r.s+i; memcpy(c.p,v,12); cs.push_back(c); if(cs.size()>=2000000) break; } }
    printf("pid=%d regions=%zu band=0x%llx-0x%llx  harvested=%zu 3D-pos; WALK %ds...\n",
        pid,mem.size(),(ull)g_lo,(ull)g_hi,cs.size(),sl); fflush(stdout);
    sleep(sl);
    // interval 1: keep walk-distance movers
    std::vector<C> s1;
    for(auto& c:cs){ float q[3]; if(!LR(c.a,q,12)) continue;
        float d=sqrtf((q[0]-c.p[0])*(q[0]-c.p[0])+(q[1]-c.p[1])*(q[1]-c.p[1])+(q[2]-c.p[2])*(q[2]-c.p[2]));
        if(d>=0.3f&&d<=12.f){ memcpy(c.p+3,q,12); s1.push_back(c); } }
    printf("after interval1: %zu walkers; WALK %ds more...\n",s1.size(),sl); fflush(stdout);
    sleep(sl);
    // interval 2: keep those that kept walking roughly FORWARD (continuous, not jitter/recycle)
    std::vector<C> s2;
    for(auto& c:s1){ float q[3]; if(!LR(c.a,q,12)) continue;
        float d1x=c.p[3]-c.p[0],d1z=c.p[5]-c.p[2], d2x=q[0]-c.p[3],d2z=q[2]-c.p[5];
        float d=sqrtf(d2x*d2x+(q[1]-c.p[4])*(q[1]-c.p[4])+d2z*d2z);
        if(d<0.3f||d>12.f) continue;
        if(d1x*d2x+d1z*d2z<=0) continue;              // direction reversed/random -> not a walk
        memcpy(c.p+6,q,12); s2.push_back(c); }
    printf("=== %zu smooth walkers (moved walk-dist, same heading, BOTH intervals) ===\n",s2.size());

    // best-effort: recover each survivor's object klass + posoff (scan back for a klass ptr)
    std::map<std::pair<addr_t,int>,int> grp;        // (klass,posoff) -> count
    std::map<std::pair<addr_t,int>,addr_t> sample;  // -> one survivor addr
    for(auto& c:s2){ for(int off=0;off<=0x120;off+=4){ addr_t base=c.a-off; addr_t K;
        auto pk=pat(base,8); if(!pk) continue; memcpy(&K,pk,8); if(!in_band(K)) continue;
        addr_t kk; auto pkk=pat(K,8); if(!pkk) continue; memcpy(&kk,pkk,8); if(!in_band(kk)) continue;
        auto key=std::make_pair(K,off); grp[key]++; if(!sample.count(key)) sample[key]=c.a; break; } }
    std::vector<std::pair<std::pair<addr_t,int>,int>> top(grp.begin(),grp.end());
    std::sort(top.begin(),top.end(),[](auto&a,auto&b){ return a.second>b.second; });
    int shown=0;
    for(auto& t:top){ addr_t K=t.first.first; int off=t.first.second; int n=t.second; if(n<2) continue;
        printf("klass=0x%llx posoff=0x%x  walkers=%d\n",(ull)K,off,n);
        if(++shown>=12) break; }
    puts("--- raw survivor tracks (p0 -> p1 -> p2) ---");
    shown=0; for(auto& c:s2){ printf("  @0x%llx (%.2f,%.2f,%.2f)->(%.2f,%.2f,%.2f)->(%.2f,%.2f,%.2f)\n",
        (ull)c.a,c.p[0],c.p[1],c.p[2],c.p[3],c.p[4],c.p[5],c.p[6],c.p[7],c.p[8]);
        if(++shown>=30){ puts("  ...(cap)"); break; } }
    if(s2.empty()) puts("no smooth walker -> nobody walked continuously for the whole window; retry while moving");
    return 0;
}

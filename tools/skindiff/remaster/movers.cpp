// movers.cpp — corrected Remaster player finder: PER-OBJECT movement (same address A->B) with a move-FRACTION
// gate, so static node pools (e.g. the 1980-slot 0x79a21b4ee0 waypoint array, 0% moving) are rejected and a
// roster-sized store with real walkers survives. For each klass it samples <=64 live instances, records the
// TRUE total count, finds offsets holding a groundish non-degenerate Vec3, and after a walk window ranks
// (klass,off) by how many of THOSE SAME objects moved and what fraction. READ-ONLY.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ movers.cpp -o movers
// Run:   movers [sleep=8]      (players MOVE during the window)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <array>
#include <map>
#include <unordered_map>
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
static bool Rk(addr_t a,addr_t& o){ auto p=pat(a,8); if(!p) return false; memcpy(&o,p,8); return true; }
static bool groundish(const float* v){
    if(!std::isfinite(v[0])||!std::isfinite(v[1])||!std::isfinite(v[2])) return false;
    if(fabsf(v[0])>2000||fabsf(v[2])>2000) return false; if(v[1]<-30||v[1]>120) return false;
    return fabsf(v[0])+fabsf(v[2])>1.0f;   // non-degenerate: not an (angle,0,0) / (0,0,angle) axis read
}
int main(int argc,char** argv){
    int slp=argc>1?atoi(argv[1]):8;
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
    printf("pid=%d regions=%zu band=0x%llx-0x%llx\n",pid,mem.size(),(ull)g_lo,(ull)g_hi);

    // discover objects grouped by klass: sample <=64 instance addrs; record TRUE total count
    std::unordered_map<addr_t,std::vector<addr_t>> inst; std::unordered_map<addr_t,int> cnt;
    for(auto& r:mem) for(size_t i=0;i+0x10<=r.b.size();i+=8){ addr_t K; memcpy(&K,r.b.data()+i,8);
        if(!in_band(K)) continue; addr_t kk; if(!Rk(K,kk)||!in_band(kk)) continue;
        cnt[K]++; auto& e=inst[K]; if(e.size()<64) e.push_back(r.s+i); }

    // snapshot: for each (klass,off) with >=2 sampled live groundish Vec3s, record the SAME objects' vecs
    struct Row{ addr_t klass; int off; addr_t obj; float a[3],b[3]; };
    std::vector<Row> rows;
    for(auto& kv:inst){ auto& eg=kv.second;
        for(int off=0x10;off<=0xC0;off+=4){ std::vector<addr_t> live; std::vector<std::array<float,3>> vs;
            for(auto e:eg){ auto pp=pat(e+off,12); if(!pp) continue; float v[3]; memcpy(v,pp,12);
                if(groundish(v)){ live.push_back(e); vs.push_back({v[0],v[1],v[2]}); } }
            if(live.size()<2) continue;
            for(size_t j=0;j<live.size();j++){ Row r{kv.first,off,live[j],{vs[j][0],vs[j][1],vs[j][2]},{}}; rows.push_back(r); } } }
    printf("%zu object-offset samples; MOVE for %ds...\n",rows.size(),slp); fflush(stdout); sleep(slp);
    for(auto& r:rows) LR(r.obj+r.off,r.b,12);
    // aggregate per (klass,off): live sampled count + how many of those SAME objects moved
    struct Agg{ int live=0,moved=0; };
    std::map<std::pair<addr_t,int>,Agg> agg;
    for(auto& r:rows){ auto& A=agg[{r.klass,r.off}]; A.live++;
        float d=sqrtf((r.b[0]-r.a[0])*(r.b[0]-r.a[0])+(r.b[1]-r.a[1])*(r.b[1]-r.a[1])+(r.b[2]-r.a[2])*(r.b[2]-r.a[2]));
        if(d>0.25f&&d<300.f) A.moved++; }
    // keep best off per klass; gate: live 2..64, moved>=2, fraction>=0.3 (kills static node pools)
    std::map<addr_t,std::pair<int,Agg>> best;   // klass -> (off,agg)
    for(auto& kv:agg){ auto& A=kv.second; if(A.live<2||A.live>64||A.moved<2) continue;
        if((float)A.moved/A.live<0.30f) continue;
        auto it=best.find(kv.first.first);
        if(it==best.end()||A.moved>it->second.second.moved) best[kv.first.first]={kv.first.second,A}; }
    std::vector<std::pair<addr_t,std::pair<int,Agg>>> top(best.begin(),best.end());
    std::sort(top.begin(),top.end(),[](auto&a,auto&b){ return a.second.second.moved>b.second.second.moved; });
    printf("=== %zu klasses with real per-object movement (fraction>=30%%) ===\n",top.size());

    int shown=0;
    for(auto& t:top){ addr_t K=t.first; int off=t.second.first; Agg A=t.second.second;
        printf("\nklass=0x%llx POSOFF=0x%x truecount=%d live=%d moved=%d frac=%.0f%%\n",
            (ull)K,off,cnt[K],A.live,A.moved,100.0*A.moved/A.live);
        int ln=0;
        for(auto& r:rows){ if(r.klass!=K||r.off!=off) continue;
            float d=sqrtf((r.b[0]-r.a[0])*(r.b[0]-r.a[0])+(r.b[1]-r.a[1])*(r.b[1]-r.a[1])+(r.b[2]-r.a[2])*(r.b[2]-r.a[2]));
            uint8_t t0=0,t1=0; LR(r.obj+0x30,&t0,1); LR(r.obj+0x34,&t1,1);
            printf("   obj=0x%llx (%.2f,%.2f,%.2f)->(%.2f,%.2f,%.2f) d=%.2f  b30=%u b34=%u%s\n",
                (ull)r.obj,r.a[0],r.a[1],r.a[2],r.b[0],r.b[1],r.b[2],d,t0,t1,(d>0.25f&&d<300.f)?"  MOVED":"");
            if(++ln>=16) break; }
        if(++shown>=8) break; }
    if(top.empty()) puts("no klass had >=2 same-address objects move -> nobody walked, or window too short");
    return 0;
}

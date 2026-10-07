// Standoff2 remaster: wide-band player-entity finder (authorized, own device, READ-ONLY).
// Convergence of livepos (klass-population tally -> varying ground Vec3) + posklass (embedded NetObjectId)
// + a live move-diff, all on THIS launch's real band (0x70..-0x80.., not the stale 0x70xx the old tools
// hardcode). Net-object 0x79f1813610 has identity but NO position (netmove/netpos). So find the OTHER
// system: a klass with player-count instances (2..24), each holding a ground-plane Vec3 that DIFFERS
// across instances AND moves when players walk. Then probe each for an id/owner lane to tie team.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ playerscan.cpp -o playerscan
// Run:   playerscan [sleep=8]      (players MOVE during the window)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <array>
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
static bool vec3c(addr_t a,float* v){ auto p=pat(a,12); if(!p) return false; memcpy(v,p,12); return true; }
static bool groundish(const float* v){
    if(!std::isfinite(v[0])||!std::isfinite(v[1])||!std::isfinite(v[2])) return false;
    if(fabsf(v[0])>2000||fabsf(v[2])>2000) return false; if(v[1]<-30||v[1]>120) return false;
    return fabsf(v[0])+fabsf(v[2])>1.0f;
}
struct Cand{ addr_t klass; int off,count; };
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

    std::unordered_map<addr_t,std::vector<addr_t>> inst;      // klass -> instance bases (cap 24)
    for(auto& r:mem) for(size_t i=0;i+0x10<=r.b.size();i+=8){ addr_t K; memcpy(&K,r.b.data()+i,8);
        if(!in_band(K)) continue; addr_t kk; if(!Rk(K,kk)||!in_band(kk)) continue;
        auto& e=inst[K]; if(e.size()<24) e.push_back(r.s+i); }

    std::vector<Cand> cands;                                   // klass pop 2..24, varying groundish Vec3
    for(auto& kv:inst){ int c=(int)kv.second.size(); if(c<2||c>24) continue; auto& eg=kv.second;
        for(int off=0x10;off<=0xB0;off+=4){ std::vector<std::array<float,3>> vs; bool ok=true;
            for(auto e:eg){ float v[3]; if(!vec3c(e+off,v)||!groundish(v)){ ok=false; break; } vs.push_back({v[0],v[1],v[2]}); }
            if(!ok) continue; bool varies=false;
            for(size_t j=1;j<vs.size();j++) if(fabsf(vs[j][0]-vs[0][0])+fabsf(vs[j][2]-vs[0][2])>1.0f){ varies=true; break; }
            if(varies) cands.push_back({kv.first,off,c}); } }
    printf("=== %zu (klass,off) population candidates; move-confirming ===\n",cands.size());

    // live move-diff: snapshot every candidate instance's Vec3, sleep, re-read
    struct Row{ int ci; addr_t obj; float a[3]; };
    std::vector<Row> rows;
    for(size_t ci=0;ci<cands.size();ci++) for(auto e:inst[cands[ci].klass]){ Row r{(int)ci,e+cands[ci].off,{}}; LR(r.obj,r.a,12); rows.push_back(r); }
    printf("MOVE for %ds...\n",slp); fflush(stdout); sleep(slp);
    std::unordered_map<int,int> moved;                         // ci -> #instances that moved
    for(auto& r:rows){ float b[3]; if(!LR(r.obj,b,12)) continue;
        float d=sqrtf((b[0]-r.a[0])*(b[0]-r.a[0])+(b[1]-r.a[1])*(b[1]-r.a[1])+(b[2]-r.a[2])*(b[2]-r.a[2]));
        if(d>0.25f&&d<300.f) moved[r.ci]++; }

    // report, moved-first
    std::vector<int> order; for(size_t i=0;i<cands.size();i++) order.push_back((int)i);
    std::sort(order.begin(),order.end(),[&](int a,int b){ return moved[a]>moved[b]; });
    int shown=0;
    for(int ci:order){ auto& c=cands[ci]; int mv=moved.count(ci)?moved[ci]:0; if(shown>0&&mv==0&&shown>=8) break;
        printf("\nklass=0x%llx posoff=0x%x count=%d moved=%d\n",(ull)c.klass,c.off,c.count,mv);
        // probe an id/owner lane shared across instances
        auto& eg=inst[c.klass]; int idoff=-1,owoff=-1;
        for(int off=0x08;off<=0x40;off+=4){ bool ok=true; for(auto e:eg){ uint32_t id; if(!LR(e+off,&id,4)||id==0||id>=0x08000000u){ ok=false; break; } } if(ok){ idoff=off; break; } }
        for(int off=0x08;off<=0x40;off++){ bool ok=true; for(auto e:eg){ uint8_t ow; if(!LR(e+off,&ow,1)||ow>=64){ ok=false; break; } } if(ok){ owoff=off; break; } }
        for(size_t j=0;j<eg.size()&&j<12;j++){ float v[3]={}; LR(eg[j]+c.off,v,12);
            uint32_t id=0; uint8_t ow=0; if(idoff>=0) LR(eg[j]+idoff,&id,4); if(owoff>=0) LR(eg[j]+owoff,&ow,1);
            printf("   obj=0x%llx (%.2f,%.2f,%.2f)  id@0x%x=%u owner@0x%x=%u\n",(ull)eg[j],v[0],v[1],v[2],idoff,id,owoff,ow); }
        if(++shown>=24){ puts("...(cap)"); break; } }
    if(cands.empty()) puts("no population candidate -> players not a plain uniform-klass pos array (likely native Unity transforms)");
    return 0;
}

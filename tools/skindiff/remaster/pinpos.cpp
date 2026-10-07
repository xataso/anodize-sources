// pinpos.cpp — confirm Remaster player-position klass: pin exact pos offset + find team lane. READ-ONLY.
// Re-discovers position klasses by signature (klass ptrs are per-launch), move-confirms over a walk window,
// then for top movers: (1) keeps the LOWEST clean pos triple (Y=height in [-10,15], groundish, moves
// coherently) to kill sliding-window dupes, (2) scans small lanes 0x08..0x60 (i32 & byte) for an
// identity-stable field with 2..6 distinct repeated small values across the roster = team/owner candidate.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ pinpos.cpp -o pinpos
// Run:   pinpos [sleep=8]      (players MOVE during the window)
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
    return fabsf(v[0])+fabsf(v[2])>1.0f;
}
// clean = groundish + Y in a plausible stand/crouch/jump band (rejects sliding-window off-by-4 dupes)
static bool cleanpos(const float* v){ return groundish(v) && v[1]>-10.f && v[1]<15.f; }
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

    // discover object instances: 8-aligned in-band word K whose *K is in-band (object -> klass -> klass ptr)
    std::unordered_map<addr_t,std::vector<addr_t>> inst;
    for(auto& r:mem) for(size_t i=0;i+0x10<=r.b.size();i+=8){ addr_t K; memcpy(&K,r.b.data()+i,8);
        if(!in_band(K)) continue; addr_t kk; if(!Rk(K,kk)||!in_band(kk)) continue;
        auto& e=inst[K]; if(e.size()<32) e.push_back(r.s+i); }   // cap 32: >10-roster, so count==32 flags a pool

    // candidate (klass,off): 2..32 instances with a CLEAN pos triple that VARIES across instances
    struct Cand{ addr_t klass; int off,count; };
    std::vector<Cand> cands;
    for(auto& kv:inst){ int c=(int)kv.second.size(); if(c<2||c>32) continue; auto& eg=kv.second;
        for(int off=0x10;off<=0xC0;off+=4){ std::vector<std::array<float,3>> vs; bool ok=true;
            for(auto e:eg){ auto pp=pat(e+off,12); if(!pp){ok=false;break;} float v[3]; memcpy(v,pp,12);
                if(!cleanpos(v)){ ok=false; break; } vs.push_back({v[0],v[1],v[2]}); }
            if(!ok) continue; bool varies=false;
            for(size_t j=1;j<vs.size();j++) if(fabsf(vs[j][0]-vs[0][0])+fabsf(vs[j][2]-vs[0][2])>1.0f){ varies=true; break; }
            if(varies) cands.push_back({kv.first,off,c}); } }

    // move-confirm: snapshot every candidate instance's triple, sleep while players walk, re-read
    struct Row{ int ci; addr_t a; float v[3]; };
    std::vector<Row> rows;
    for(size_t ci=0;ci<cands.size();ci++) for(auto e:inst[cands[ci].klass]){ Row r{(int)ci,e+cands[ci].off,{}}; LR(r.a,r.v,12); rows.push_back(r); }
    printf("%zu clean (klass,off) candidates; MOVE for %ds...\n",cands.size(),slp); fflush(stdout); sleep(slp);
    std::unordered_map<int,int> moved;
    for(auto& r:rows){ float b[3]; if(!LR(r.a,b,12)) continue;
        float d=sqrtf((b[0]-r.v[0])*(b[0]-r.v[0])+(b[1]-r.v[1])*(b[1]-r.v[1])+(b[2]-r.v[2])*(b[2]-r.v[2]));
        if(d>0.25f&&d<300.f) moved[r.ci]++; }
    // keep the LOWEST-off confirmed candidate per klass (sliding window dupes share the same klass+move)
    std::map<addr_t,int> best;
    for(size_t ci=0;ci<cands.size();ci++){ int mv=moved.count(ci)?moved[ci]:0; if(mv==0) continue;
        auto it=best.find(cands[ci].klass);
        if(it==best.end()){ best[cands[ci].klass]=(int)ci; continue; }
        int bci=it->second, bmv=moved[bci];
        if(mv>bmv || (mv==bmv && cands[ci].off<cands[bci].off)) it->second=(int)ci; }
    std::vector<int> top; for(auto& kv:best) top.push_back(kv.second);
    std::sort(top.begin(),top.end(),[&](int a,int b){ return moved[a]>moved[b]; });
    printf("=== %zu move-confirmed position klasses ===\n",top.size());

    int shown=0;
    for(int ci:top){ auto& c=cands[ci]; auto& eg=inst[c.klass];
        printf("\nklass=0x%llx POSOFF=0x%x count=%d moved=%d\n",(ull)c.klass,c.off,c.count,moved[ci]);
        // team scan (i32): identity-stable small lane, 2..6 distinct repeated values in [0,256]
        for(int off=0x08;off<=0x60;off+=4){ if(off>=c.off-8&&off<c.off+12) continue;
            std::map<int,int> dist; for(auto e:eg){ int32_t a; if(LR(e+off,&a,4)) dist[a]++; }
            int d=(int)dist.size(); if(d<2||d>6) continue; bool ok=true;
            for(auto&kv:dist){ if(kv.second<2||kv.first<0||kv.first>256) ok=false; }
            if(ok){ printf("   team? i32@0x%x:",off); for(auto&kv:dist) printf(" %d x%d",kv.first,kv.second); puts(""); } }
        // team scan (u8): tiny side ids 0..8, 2..4 distinct repeated
        for(int off=0x08;off<=0x60;off++){ if(off>=c.off&&off<c.off+12) continue;
            std::map<int,int> dist; for(auto e:eg){ uint8_t a; if(LR(e+off,&a,1)) dist[a]++; }
            int d=(int)dist.size(); if(d<2||d>4) continue; bool ok=true;
            for(auto&kv:dist){ if(kv.second<2||kv.first>8) ok=false; }
            if(ok){ printf("   team? u8@0x%x:",off); for(auto&kv:dist) printf(" %d x%d",kv.first,kv.second); puts(""); } }
        for(size_t j=0;j<eg.size()&&j<16;j++){ float v[3]={}; LR(eg[j]+c.off,v,12);
            printf("   obj=0x%llx (%.2f,%.2f,%.2f)\n",(ull)eg[j],v[0],v[1],v[2]); }
        if(++shown>=6) break; }
    if(top.empty()) puts("no move-confirmed clean position klass (not in an active match / nobody moved)");
    return 0;
}

// finish.cpp — close Remaster ESP recovery in ONE live run (bots OK). READ-ONLY.
// Re-finds the player-position klass by its ROLLBACK-RING signature: dedupe pos@posoff by (x,z);
// real players = a handful of "fat" cells (each ~100s of near-identical copies) spread across the map
// in 2D at human height. Junk klasses (1D counters, flag pools, ring=1 scatter) fail fat/2D-spread/Y.
// Then it takes TWO snapshots 250ms apart, matches players by position, and keeps only STATIC lanes
// (value unchanged over time per player) = true attributes: 2..4-value = TEAM, all-distinct = ID.
// Launch-proof: klass ptr is per-launch, pass "auto"; posoff 0x64 persists until a game update.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ finish.cpp -o finish
// Run:   finish [klass_hex=auto] [posoff_hex=64]
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <array>
#include <algorithm>
#include <map>
#include <unordered_map>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
using addr_t=uintptr_t; using ull=unsigned long long;
static int mem_fd=-1; static addr_t g_lo=0x7000000000ULL,g_hi=0x8000000000ULL;
static bool in_band(addr_t v){ return v>=g_lo&&v<g_hi; }
static bool LR(addr_t a,void* d,size_t n){ return pread(mem_fd,d,n,(off_t)a)==(ssize_t)n; }
static pid_t find_pid(const char* pkg){
    DIR* d=opendir("/proc"); if(!d) return -1; pid_t f=-1;
    while(dirent* e=readdir(d)){ char* z; long v=strtol(e->d_name,&z,10); if(z==e->d_name||*z) continue;
        char q[64],n[256]={}; snprintf(q,sizeof q,"/proc/%ld/cmdline",v);
        int fd=open(q,O_RDONLY); if(fd<0) continue; ssize_t k=read(fd,n,sizeof n-1); close(fd);
        if(k>0&&!strcmp(n,pkg)){ f=(pid_t)v; break; } } closedir(d); return f;
}
struct RB{ addr_t s,e; std::vector<uint8_t> b; };
static std::vector<RB> mem;
static const uint8_t* pat(addr_t a,size_t n){ int lo=0,hi=(int)mem.size()-1;
    while(lo<=hi){ int m=(lo+hi)/2; if(a<mem[m].s) hi=m-1; else if(a>=mem[m].e) lo=m+1;
        else { if(a+n>mem[m].e) return nullptr; return mem[m].b.data()+(a-mem[m].s); } } return nullptr; }
static bool groundish(const float* v){                 // loose per-object gate; group gates do the real work
    if(!std::isfinite(v[0])||!std::isfinite(v[1])||!std::isfinite(v[2])) return false;
    if(fabsf(v[0])>2000||fabsf(v[2])>2000) return false; if(v[1]<-30||v[1]>120) return false;
    return fabsf(v[0])+fabsf(v[2])>0.5f;
}
static int rk(float f){ return (int)lroundf(f*2); }    // 0.5m dedupe grid
static const int RINGMIN=20;                            // snapshot: a real player's rollback ring is deep
static const int RINGLIVE=10;                           // live re-read: keep groups with a real ring

int main(int argc,char** argv){
    addr_t PIN=(argc>1&&strcmp(argv[1],"auto"))?(addr_t)strtoull(argv[1],0,16):0;
    int POFF=argc>2?(int)strtol(argv[2],0,16):0x64;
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
    printf("pid=%d regions=%zu band=0x%llx-0x%llx posoff=0x%x\n",pid,mem.size(),(ull)g_lo,(ull)g_hi,POFF);

    addr_t K=PIN;
    if(!K){ // re-find by rollback-ring signature: per klass, dedupe pos@POFF; score fat+spread+Y
        struct Cell{ int cnt=0; float ysum=0; };
        struct KG{ std::map<std::pair<int,int>,Cell> cells; };
        std::unordered_map<addr_t,KG> grp;
        for(auto& r:mem) for(size_t i=0;i+0x10<=r.b.size();i+=8){ addr_t W; memcpy(&W,r.b.data()+i,8);
            if(!in_band(W)) continue; auto pk=pat(W,8); if(!pk) continue; addr_t kk; memcpy(&kk,pk,8); if(!in_band(kk)) continue;
            auto pv=pat(r.s+i+POFF,12); if(!pv) continue; float v[3]; memcpy(v,pv,12); if(!groundish(v)) continue;
            auto& g=grp[W]; auto key=std::make_pair(rk(v[0]),rk(v[2]));
            if(g.cells.size()<512||g.cells.count(key)){ auto& c=g.cells[key]; c.cnt++; c.ysum+=v[1]; } }
        struct Cand{ addr_t k; int fat; float xs,zs,ylo,yhi; };
        std::vector<Cand> q;
        for(auto& kv:grp){ float xmn=1e9,xmx=-1e9,zmn=1e9,zmx=-1e9,ylo=1e9,yhi=-1e9; int fat=0;
            for(auto& ce:kv.second.cells){ if(ce.second.cnt<RINGMIN) continue; fat++;
                float cx=ce.first.first*0.5f,cz=ce.first.second*0.5f,cy=ce.second.ysum/ce.second.cnt;
                xmn=std::min(xmn,cx);xmx=std::max(xmx,cx);zmn=std::min(zmn,cz);zmx=std::max(zmx,cz);
                ylo=std::min(ylo,cy);yhi=std::max(yhi,cy); }
            if(fat<2||fat>16) continue; float xs=xmx-xmn,zs=zmx-zmn;
            if(xs<6||zs<6) continue;                 // real 2D map spread -> kills 1D counters/flag pools
            if(ylo<-10||yhi>20) continue;            // human height band
            q.push_back({kv.first,fat,xs,zs,ylo,yhi}); }
        std::sort(q.begin(),q.end(),[](auto&a,auto&b){ return a.xs+a.zs>b.xs+b.zs; }); // most map-spread = most player-like
        printf("=== %zu player-store candidates (fat rings>=%d, 2D spread, human Y) ===\n",q.size(),RINGMIN);
        for(size_t j=0;j<q.size()&&j<10;j++) printf("  klass=0x%llx fat=%d xspan=%.1f zspan=%.1f Y=[%.2f,%.2f]\n",
            (ull)q[j].k,q[j].fat,q[j].xs,q[j].zs,q[j].ylo,q[j].yhi);
        if(q.empty()){ puts("no player-store klass -> get in a populated round and rerun"); return 5; }
        K=q[0].k; }
    printf("using klass=0x%llx\n",(ull)K);

    // instance addresses of K (stable within launch); snapshot = live-read each, group by (x,z), keep fat
    std::vector<addr_t> inst;
    for(auto& r:mem) for(size_t i=0;i+8<=r.b.size();i+=8){ addr_t W; memcpy(&W,r.b.data()+i,8); if(W==K) inst.push_back(r.s+i); }
    struct Player{ float cx,cz,y; int ring; uint8_t b[0x120]; };
    auto snapshot=[&](std::vector<Player>& out){
        std::vector<std::array<uint8_t,0x120>> blk; std::vector<float> px,py,pz;
        for(auto a:inst){ std::array<uint8_t,0x120> o; if(!LR(a,o.data(),0x120)) continue;
            float* v=(float*)(o.data()+POFF); if(!groundish(v)) continue;
            blk.push_back(o); px.push_back(v[0]); py.push_back(v[1]); pz.push_back(v[2]); }
        std::map<std::pair<int,int>,std::vector<int>> g;
        for(int i=0;i<(int)blk.size();i++) g[{rk(px[i]),rk(pz[i])}].push_back(i);
        for(auto& kv:g){ if((int)kv.second.size()<RINGLIVE) continue; int r0=kv.second[0];
            Player pl; pl.cx=px[r0]; pl.cz=pz[r0]; pl.y=py[r0]; pl.ring=(int)kv.second.size();
            memcpy(pl.b,blk[r0].data(),0x120); out.push_back(pl); } };
    std::vector<Player> S0,S1; snapshot(S0); usleep(250000); snapshot(S1);
    std::vector<int> m(S0.size(),-1);                   // match S0->nearest S1 within 3m (players barely move in 250ms)
    for(size_t i=0;i<S0.size();i++){ float bd=9; for(size_t j=0;j<S1.size();j++){
        float dx=S0[i].cx-S1[j].cx,dz=S0[i].cz-S1[j].cz,d=dx*dx+dz*dz; if(d<bd){ bd=d; m[i]=(int)j; } } }
    int ng=0; for(int x:m) if(x>=0) ng++;
    printf("instances=%zu playersS0=%zu playersS1=%zu matched=%d\n",inst.size(),S0.size(),S1.size(),ng);
    puts("players (S0):"); for(size_t i=0;i<S0.size();i++)
        printf("  [%zu] (%.1f,%.2f,%.1f) ring=%d %s\n",i,S0[i].cx,S0[i].y,S0[i].cz,S0[i].ring,m[i]<0?"(unmatched)":"");

    auto rdv=[&](const uint8_t* b,int off,int w){ long v=0; memcpy(&v,b+off,w); return v; };
    auto scan=[&](int w){ for(int off=0x08;off+w<=0x120;off+=4){ if(off<POFF+12&&off+w>POFF) continue;
        bool stat=true; std::map<long,int> acc;                 // STATIC = unchanged over 250ms for every matched player
        for(size_t i=0;i<S0.size();i++){ if(m[i]<0) continue;
            long a=rdv(S0[i].b,off,w),b=rdv(S1[m[i]].b,off,w); if(a!=b){ stat=false; break; } acc[a]++; }
        if(!stat) continue; int d=(int)acc.size();
        if(d>=2&&d<=4){ printf("  TEAM? i%d@0x%x: ",w*8,off);
            for(size_t i=0;i<S0.size();i++){ if(m[i]<0){ printf("- "); continue; } printf("%ld ",rdv(S0[i].b,off,w)); } puts(""); }
        else if(ng>=4&&d>=ng-1){ printf("  ID?   i%d@0x%x (%d distinct): ",w*8,off,d);
            for(size_t i=0;i<S0.size();i++){ if(m[i]<0){ printf("- "); continue; } printf("%ld ",rdv(S0[i].b,off,w)); } puts(""); } } };
    puts("=== STATIC lanes (unchanged over 250ms) — values listed per player index above ===");
    scan(1); scan(4);
    return 0;
}

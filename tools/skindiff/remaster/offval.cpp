// offval.cpp — one-shot EXTERNAL validator for Standoff2 1.0.0 ARM64 offsets lifted (statically) from
// the LemmingRMT internal source. READ-ONLY (process_vm_readv). Proves, live, in one run:
//   * player walk  njh(ClientWorld)+0x40 -> gat+0x30 -> gzx+0x18 -> yjk{items@0x10,count@0x18} -> ake[]
//   * ake fields   pos@0x64, localOwned@0x44, team@0x90, stats@0x70 -> ylw{hp@0x10,maxHp@0x14,armor@0x16}
//   * camera VP    native cam caches worldToCamera@+0x70 & projection@+0xB0 (col-major, adjacent) ->
//                  world->screen each player -> NDC on-screen == matrices are the real VP (+liveness).
// Build (device): "$CXX" -std=c++17 -O2 -static-libstdc++ offval.cpp -o offval
// Self-check (host): c++ -DSELFTEST -std=c++17 offval.cpp -o t && ./t
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <vector>
#include <algorithm>
using addr_t = uint64_t;
struct Vec3 { float x, y, z; };

// ---- pure world->screen core (col-major Unity matrices), tested under SELFTEST ----
static bool finite_f(float f){ return f==f && f<3.0e38f && f>-3.0e38f; }
static float at(const float* m,int r,int c){ return m[c*4+r]; }                 // col-major index
static void mul(const float* m,const float* v,float* o){                        // o = m * v (4-vec)
    for(int r=0;r<4;r++) o[r]=at(m,r,0)*v[0]+at(m,r,1)*v[1]+at(m,r,2)*v[2]+at(m,r,3)*v[3]; }
// project world point through worldToCamera(wc)+projection(p). ndc[2] filled; depth = metres in front.
static bool w2s(const float* wc,const float* p,const Vec3& w,float ndc[2],float* depth){
    float v[4]={w.x,w.y,w.z,1.f},vo[4],co[4]; mul(wc,v,vo); mul(p,vo,co);
    float d=-vo[2]; if(d<=0.05f) return false;                                  // Unity cam looks down -Z
    if(fabsf(co[3])<=1e-4f) return false; ndc[0]=co[0]/co[3]; ndc[1]=co[1]/co[3];
    if(depth)*depth=d; return finite_f(ndc[0])&&finite_f(ndc[1]); }
static float clen(const float* m,int c){ return sqrtf(at(m,0,c)*at(m,0,c)+at(m,1,c)*at(m,1,c)+at(m,2,c)*at(m,2,c)); }
// worldToCamera signature: rigid transform, col-major -> bottom row (0,0,0,1), rotation columns unit-length.
static bool viewsig(const float* m){
    if(fabsf(m[3])>1e-3f||fabsf(m[7])>1e-3f||fabsf(m[11])>1e-3f||fabsf(m[15]-1.f)>1e-2f) return false;
    for(int c=0;c<3;c++){ float l=clen(m,c); if(l<0.9f||l>1.1f) return false; } return true; }
// projection signature: perspective, col-major -> m00,m11 nonzero; third row of w = (0,0,-1,0) tail.
static bool projsig(const float* p){
    for(int i=0;i<16;i++) if(!finite_f(p[i])) return false;
    return fabsf(p[0])>1e-3f && fabsf(p[5])>1e-3f && fabsf(p[11]+1.f)<0.2f && fabsf(p[15])<1e-2f
        && fabsf(p[3])<1e-3f && fabsf(p[7])<1e-3f; }

// RVAs (g_base-relative) from LemmingRMT jni/src/game/offsets.hpp, 1.0.0 ARM64 libunity.so.
namespace rva { enum : addr_t {
    ake=0xC202058, njh=0xC2062E0, gat=0xC203D50, gzx=0xC204210, ylw=0xC209D38 }; }      // TypeInfo slots
namespace fo  { enum : addr_t {                                                          // field offsets
    njh_registry=0x40, gat_store=0x30, gzx_objects=0x18, yjk_items=0x10, yjk_count=0x18,
    arr_data=0x20, ake_local=0x44, ake_pos=0x64, ake_stats=0x70, ake_team=0x90,
    ylw_hp=0x10, ylw_maxhp=0x14, ylw_armor=0x16 }; }

#ifndef SELFTEST
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/uio.h>
#include <sys/syscall.h>
static int g_pid=-1; static addr_t g_base=0, g_lo=0x7000000000ULL, g_hi=0x8000000000ULL;
static bool rd(addr_t a,void* d,size_t n){ iovec l{d,n},r{(void*)a,n};
    return (size_t)syscall(SYS_process_vm_readv,g_pid,&l,1,&r,1,0)==n; }
template<class T> static T R(addr_t a){ T v{}; rd(a,&v,sizeof v); return v; }
static bool band(addr_t v){ return v>=g_lo&&v<g_hi; }
static pid_t find_pid(const char* pkg){ DIR* d=opendir("/proc"); if(!d) return -1; pid_t f=-1;
    while(dirent* e=readdir(d)){ char* z; long v=strtol(e->d_name,&z,10); if(z==e->d_name||*z) continue;
        char q[64],n[256]={}; snprintf(q,sizeof q,"/proc/%ld/cmdline",v);
        int fd=open(q,O_RDONLY); if(fd<0) continue; ssize_t k=read(fd,n,sizeof n-1); close(fd);
        if(k>0&&!strcmp(n,pkg)){ f=(pid_t)v; break; } } closedir(d); return f; }
// ELF image base candidates = libunity.so mappings at file offset 0. There are >1: the loader keeps a
// raw whole-file r-- map (unrelocated — pointer slots still hold file bytes) AND the real relocated
// image. Only the latter yields in-band class ptrs, so caller picks by validating base+rva.
static std::vector<addr_t> module_bases(int pid,const char* so){ char p[64]; snprintf(p,sizeof p,"/proc/%d/maps",pid);
    FILE* f=fopen(p,"r"); std::vector<addr_t> out; if(!f) return out; char line[1024];
    while(fgets(line,sizeof line,f)){ if(!strstr(line,so)) continue;
        unsigned long long s=0,e=0,off=1; char pm[8]={};
        if(sscanf(line,"%llx-%llx %7s %llx",&s,&e,pm,&off)==4 && off==0) out.push_back((addr_t)s); }
    fclose(f); return out; }

struct RB{ addr_t s; std::vector<uint8_t> b; };
static std::vector<RB> g_mem;
// read [s,e) in 1MiB chunks, keep the contiguous prefix that reads cleanly (regions tear mid-way).
static void load_regions(){ char p[64]; snprintf(p,sizeof p,"/proc/%d/maps",g_pid); FILE* f=fopen(p,"r");
    char line[1024]; addr_t lo=~0ULL,hi=0;
    while(f&&fgets(line,sizeof line,f)){ unsigned long long s=0,e=0; char pm[8]={};
        if(sscanf(line,"%llx-%llx %7s",&s,&e,pm)!=3) continue;
        if(pm[0]!='r'||pm[1]!='w'||strchr(line,'[')) continue;      // rw, not [stack]/[anon-pseudo]
        if(strchr(line,'/')&&!strstr(line,"libunity.so")) continue; // skip file-backed except libunity data seg
        if(s<g_lo||s>=g_hi||e-s<0x1000||e-s>(300ull<<20)) continue;
        RB rb; rb.s=s; rb.b.resize(e-s); size_t got=0;
        for(addr_t a=s; a<e; a+=0x100000){ size_t c=std::min<addr_t>(0x100000,e-a);
            if(!rd(a,rb.b.data()+got,c)) break; got+=c; }
        if(got<0x40) continue; rb.b.resize(got); if(s<lo)lo=s; if(s+got>hi)hi=s+got; g_mem.push_back(std::move(rb)); }
    if(f) fclose(f); if(hi){ g_lo=lo; g_hi=hi; }
    std::sort(g_mem.begin(),g_mem.end(),[](const RB&a,const RB&b){ return a.s<b.s; }); }

// walk a candidate gat(registry) -> ake player list; returns players found (empty = not a live registry).
static std::vector<addr_t> walk_registry(addr_t reg,addr_t akeClass){
    std::vector<addr_t> out;
    addr_t store=R<addr_t>(reg+fo::gat_store);          if(!band(store)) return out;
    addr_t yjk=R<addr_t>(store+fo::gzx_objects);         if(!band(yjk))   return out;
    int32_t count=R<int32_t>(yjk+fo::yjk_count);         if(count<1||count>4096) return out;
    addr_t arr=R<addr_t>(yjk+fo::yjk_items);             if(!band(arr))   return out;
    for(int k=0;k<count&&k<512;k++){ addr_t it=R<addr_t>(arr+fo::arr_data+(addr_t)k*8);
        if(!band(it)) continue; if(R<addr_t>(it)!=akeClass) continue;
        if(std::find(out.begin(),out.end(),it)==out.end()) out.push_back(it); }
    return out; }

int main(){
    g_pid=find_pid("com.axlebolt.standoff2"); if(g_pid<=0){ puts("game not running"); return 2; }
    auto bases=module_bases(g_pid,"libunity.so");
    printf("libunity maps at file-off 0: %zu\n",bases.size());
    for(addr_t base : bases){
        addr_t akeC=R<addr_t>(base+rva::ake), gatC=R<addr_t>(base+rva::gat), njhC=R<addr_t>(base+rva::njh);
        printf("  cand base=0x%llx -> ake=0x%llx njh=0x%llx gat=0x%llx  inband=%d\n",
               (unsigned long long)base,(unsigned long long)akeC,(unsigned long long)njhC,
               (unsigned long long)gatC,band(akeC)&&band(gatC));
        if(band(akeC)&&band(gatC)){ g_base=base; break; }
    }
    if(!g_base){ puts("no valid libunity.so base (root?)"); return 3; }
    addr_t akeC=R<addr_t>(g_base+rva::ake), njhC=R<addr_t>(g_base+rva::njh), gatC=R<addr_t>(g_base+rva::gat);
    printf("pid=%d base=0x%llx  classes ake=0x%llx njh=0x%llx gat=0x%llx\n",g_pid,
           (unsigned long long)g_base,(unsigned long long)akeC,(unsigned long long)njhC,(unsigned long long)gatC);
    if(!band(akeC)||!band(gatC)){ puts("class ptrs not in band -> wrong base/RVA or game not loaded"); return 4; }
    load_regions();
    printf("regions=%zu band=0x%llx-0x%llx\n",g_mem.size(),(unsigned long long)g_lo,(unsigned long long)g_hi);

    // find the live registry = gat instance whose walk yields the most ake players.
    std::vector<addr_t> players; addr_t bestReg=0;
    for(auto& rb:g_mem) for(size_t i=0;i+8<=rb.b.size();i+=8){ addr_t w; memcpy(&w,rb.b.data()+i,8);
        if(w!=gatC) continue; auto p=walk_registry(rb.s+i,akeC);
        if(p.size()>players.size()){ players=std::move(p); bestReg=rb.s+i; } }
    printf("registry=0x%llx players=%zu\n",(unsigned long long)bestReg,players.size());
    if(players.empty()){ puts("no ake players via registry -> get into a live round, re-run"); return 5; }

    // --- player field table: proves pos@0x64 / local@0x44 / team@0x90 / stats@0x70 ---
    std::vector<Vec3> pp; int t1=0,t2=0,locals=0;
    puts("  idx  address           pos(x,y,z)                 team local  hp/max armor");
    for(size_t i=0;i<players.size();i++){ addr_t a=players[i];
        Vec3 pos=R<Vec3>(a+fo::ake_pos); uint8_t team=R<uint8_t>(a+fo::ake_team), loc=R<uint8_t>(a+fo::ake_local);
        addr_t st=R<addr_t>(a+fo::ake_stats); uint16_t hp=0,mhp=0,arm=0;
        if(band(st)){ hp=R<uint16_t>(st+fo::ylw_hp); mhp=R<uint16_t>(st+fo::ylw_maxhp); arm=R<uint16_t>(st+fo::ylw_armor); }
        printf("  %2zu   0x%012llx  (%8.1f,%6.1f,%8.1f)  %4u %5u  %3u/%-3u %5u\n",i,(unsigned long long)a,
               pos.x,pos.y,pos.z,team,loc,hp,mhp,arm);
        pp.push_back(pos); if(team==1)t1++; else if(team==2)t2++; if(loc)locals++; }
    printf("  => team1=%d team2=%d local=%d  (expect ~5/5 and exactly 1 local)\n",t1,t2,locals);

    // --- pos offset finder: 0x64 reads as garbage this build. Dump plausible-coord floats for local + an enemy;
    //     the real position = 3 consecutive offsets that differ between players and look like map coords. ---
    { addr_t L=0,E=0; for(addr_t a:players){ if(R<uint8_t>(a+fo::ake_local))L=a; else if(!E)E=a; }
      uint8_t bl[0x160]={},be[0x160]={}; if(L)rd(L,bl,sizeof bl); if(E)rd(E,be,sizeof be);
      printf("field floats  local=0x%llx  enemy=0x%llx  (off: local / enemy)\n",
             (unsigned long long)L,(unsigned long long)E);
      for(int o=0x40;o<=0x140;o+=4){ float fl,fe; memcpy(&fl,bl+o,4); memcpy(&fe,be+o,4);
        bool pl=finite_f(fl)&&fabsf(fl)>0.01f&&fabsf(fl)<1e6f, pe=finite_f(fe)&&fabsf(fe)>0.01f&&fabsf(fe)<1e6f;
        if(pl||pe) printf("  +0x%03x  %12.3f / %12.3f\n",o,fl,fe); } }

    // --- MOTION TRACKER: the position is whichever 3 consecutive offsets change as you move. Re-read the
    //     local player every 300ms; print offsets whose float moved. Walk/strafe/jump while this runs. ---
    { addr_t L=0; for(addr_t a:players) if(R<uint8_t>(a+fo::ake_local)) L=a;
      if(L){ float prev[96]={}; bool have=false;
        printf("MOTION TRACK local=0x%llx  — MOVE/STRAFE/JUMP NOW (20 samples @300ms):\n",(unsigned long long)L);
        for(int s=0;s<20;s++){ uint8_t b[0x180]={}; rd(L,b,sizeof b);
          for(int o=0x40;o<=0x160;o+=4){ float f; memcpy(&f,b+o,4); int idx=(o-0x40)/4;
            if(have&&finite_f(f)&&fabsf(f-prev[idx])>0.05f&&fabsf(f)<1e6f)
              printf("  s%02d +0x%03x % 11.3f (was % 11.3f)\n",s,o,f,prev[idx]);
            prev[idx]=f; }
          have=true; usleep(300000); } } }

    // --- camera VP scan: native cam caches worldToCamera@+0x70 & projection@+0xB0 (adjacent, col-major) ---
    struct Cand{ addr_t a; int on; float sp; };
    std::vector<Cand> cands; long vhits=0,phits=0;
    for(auto& rb:g_mem){ const uint8_t* B=rb.b.data(); size_t n=rb.b.size();
        for(size_t o=0;o+128<=n;o+=4){ const float* vw=(const float*)(B+o); if(!viewsig(vw)) continue;
            vhits++; const float* pj=vw+16; if(!projsig(pj)) continue; phits++; int on=0; float xm=9,xM=-9,ym=9,yM=-9;
            for(auto& P:pp){ float nd[2],d; if(!w2s(vw,pj,P,nd,&d)) continue;
                if(fabsf(nd[0])<=1.f&&fabsf(nd[1])<=1.f){ on++; xm=std::min(xm,nd[0]);xM=std::max(xM,nd[0]);
                    ym=std::min(ym,nd[1]);yM=std::max(yM,nd[1]); } }
            if(on>=2) cands.push_back({rb.s+o,on,(xM-xm)+(yM-ym)}); } }
    std::sort(cands.begin(),cands.end(),[](const Cand&a,const Cand&b){ return a.on!=b.on?a.on>b.on:a.sp>b.sp; });
    printf("camera VP candidates=%zu  (viewsig hits=%ld, view+proj hits=%ld)\n",cands.size(),vhits,phits);
    for(size_t j=0;j<cands.size()&&j<3;j++){ Cand& c=cands[j]; float vw[16],pj[16];
        rd(c.a,vw,64); rd(c.a+64,pj,64);
        printf("[%zu] worldToCamera@0x%llx on=%d spread=%.2f\n",j,(unsigned long long)c.a,c.on,c.sp);
        for(size_t i=0;i<pp.size();i++){ float nd[2],d; bool ok=w2s(vw,pj,pp[i],nd,&d);
            printf("    p%zu (%7.1f,%6.1f,%7.1f) -> %s\n",i,pp[i].x,pp[i].y,pp[i].z,
                   ok?"":"behind"); if(ok) printf("        ndc(% .3f,% .3f) depth=%.1f%s\n",nd[0],nd[1],d,
                   (fabsf(nd[0])<=1&&fabsf(nd[1])<=1)?" ON-SCREEN":""); } }
    if(!cands.empty()){ float a0[32],a1[32]; rd(cands[0].a,a0,128); usleep(150000); rd(cands[0].a,a1,128);
        printf("liveness: top VP %s over 150ms (real camera rewrites every frame)\n",
               memcmp(a0,a1,128)?"CHANGED":"static"); }
    return 0;
}
#else
#include <cassert>
int main(){ // host: col-major GL perspective, worldToCamera = identity (cam at origin looking -Z)
    float fv=1.f/tanf(0.5f*1.047f), wc[16]={1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    float pj[16]={fv/1.777f,0,0,0, 0,fv,0,0, 0,0,-1.002f,-1, 0,0,-0.2f,0};
    assert(viewsig(wc) && projsig(pj));
    float nd[2],d; Vec3 front{0,0,-5}; assert(w2s(wc,pj,front,nd,&d) && fabsf(nd[0])<0.01f && fabsf(nd[1])<0.01f && d>0);
    Vec3 behind{0,0,5}; assert(!w2s(wc,pj,behind,nd,&d));
    Vec3 side{100,0,-5}; assert(!w2s(wc,pj,side,nd,&d) || fabsf(nd[0])>1.f);
    puts("ok"); return 0;
}
#endif


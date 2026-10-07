// espfeed.cpp — Standoff2 1.0.0 ESP data layer, END TO END, LAG-CONSCIOUS. READ-ONLY.
// Discovery ONCE (cheap registry walk -> players; bounded camera-matrix scan validated by projecting players),
// caches every address, then a short per-frame loop re-reads ONLY cached addresses (~10 players + 128B camera)
// and prints each player's SCREEN x,y + team + hp + distance. Proves pos(tof+0x10)+team(ake+0x90)+hp +
// camera VP + W2S all work together with no per-frame scanning (so the real overlay won't stutter).
// Build: "$CXX" --target=aarch64-linux-android29 -std=c++17 -O2 -static-libstdc++ espfeed.cpp -o espfeed
// Run:   espfeed [frames=25] [ms=150]   (be in a match; move to see screen coords track)
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <vector>
#include <algorithm>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/uio.h>
#include <sys/syscall.h>
using addr_t = uint64_t; using ull = unsigned long long;
static int g_pid=-1; static addr_t g_base=0, g_lo=0x7000000000ULL, g_hi=0x8000000000ULL;
static bool rd(addr_t a,void* d,size_t n){ iovec l{d,n},r{(void*)a,n};
    return (size_t)syscall(SYS_process_vm_readv,g_pid,&l,1,&r,1,0)==n; }
template<class T> static T R(addr_t a){ T v{}; rd(a,&v,sizeof v); return v; }
static bool band(addr_t v){ return v>=g_lo&&v<g_hi; }
struct Vec3{ float x,y,z; };
// ---- col-major W2S (same math offval SELFTEST-passed) ----
static bool fin(float f){ return f==f && f<3e38f && f>-3e38f; }
static float at(const float* m,int r,int c){ return m[c*4+r]; }
static void mul(const float* m,const float* v,float* o){ for(int r=0;r<4;r++) o[r]=at(m,r,0)*v[0]+at(m,r,1)*v[1]+at(m,r,2)*v[2]+at(m,r,3)*v[3]; }
static bool w2s(const float* wc,const float* p,const Vec3& w,float& sx,float& sy,float& depth,int W,int H){
    float v[4]={w.x,w.y,w.z,1},vo[4],co[4]; mul(wc,v,vo); mul(p,vo,co);
    float d=-vo[2]; if(d<=0.05f) return false; if(fabsf(co[3])<=1e-4f) return false;
    float nx=co[0]/co[3], ny=co[1]/co[3]; if(!fin(nx)||!fin(ny)) return false;
    sx=(nx+1)*0.5f*W; sy=(1-(ny+1)*0.5f)*H; depth=d; return true; }
static float clen(const float* m,int c){ return sqrtf(at(m,0,c)*at(m,0,c)+at(m,1,c)*at(m,1,c)+at(m,2,c)*at(m,2,c)); }
static bool viewsig(const float* m){ if(fabsf(m[3])>1e-3f||fabsf(m[7])>1e-3f||fabsf(m[11])>1e-3f||fabsf(m[15]-1.f)>1e-2f) return false;
    for(int c=0;c<3;c++){ float l=clen(m,c); if(l<0.9f||l>1.1f) return false; } return true; }
static bool projsig(const float* p){ for(int i=0;i<16;i++) if(!fin(p[i])) return false;
    return fabsf(p[0])>1e-3f&&fabsf(p[5])>1e-3f&&fabsf(p[11]+1.f)<0.2f&&fabsf(p[15])<1e-2f&&fabsf(p[3])<1e-3f&&fabsf(p[7])<1e-3f; }

namespace rva { enum : addr_t { ake=0xC202058, gat=0xC203D50, tof=0xC208230 }; }
namespace fo  { enum : addr_t { gat_store=0x30, gzx_objects=0x18, yjk_items=0x10, yjk_count=0x18, arr_data=0x20,
    ake_local=0x44, ake_parts=0x28, ake_stats=0x70, ake_team=0x90, tof_pos=0x10, list_items=0x10, list_count=0x18,
    ylw_hp=0x10, ylw_maxhp=0x14 }; }

static pid_t find_pid(const char* pkg){ DIR* d=opendir("/proc"); if(!d) return -1; pid_t f=-1;
    while(dirent* e=readdir(d)){ char* z; long v=strtol(e->d_name,&z,10); if(z==e->d_name||*z) continue;
        char q[64],n[256]={}; snprintf(q,sizeof q,"/proc/%ld/cmdline",v);
        int fd=open(q,O_RDONLY); if(fd<0) continue; ssize_t k=read(fd,n,sizeof n-1); close(fd);
        if(k>0&&!strcmp(n,pkg)){ f=(pid_t)v; break; } } closedir(d); return f; }
static std::vector<addr_t> module_bases(int pid,const char* so){ char p[64]; snprintf(p,sizeof p,"/proc/%d/maps",pid);
    FILE* f=fopen(p,"r"); std::vector<addr_t> out; if(!f) return out; char line[1024];
    while(fgets(line,sizeof line,f)){ if(!strstr(line,so)) continue; unsigned long long s=0,e=0,off=1; char pm[8]={};
        if(sscanf(line,"%llx-%llx %7s %llx",&s,&e,pm,&off)==4 && off==0) out.push_back((addr_t)s); } fclose(f); return out; }

struct Player{ addr_t ake,tof; };
static std::vector<Player> walk_players(addr_t reg,addr_t akeC,addr_t tofC){ std::vector<Player> out;
    addr_t store=R<addr_t>(reg+fo::gat_store); if(!band(store)) return out;
    addr_t yjk=R<addr_t>(store+fo::gzx_objects); if(!band(yjk)) return out;
    int32_t count=R<int32_t>(yjk+fo::yjk_count); if(count<1||count>4096) return out;
    addr_t arr=R<addr_t>(yjk+fo::yjk_items); if(!band(arr)) return out;
    for(int k=0;k<count&&k<512;k++){ addr_t it=R<addr_t>(arr+fo::arr_data+(addr_t)k*8);
        if(!band(it)||R<addr_t>(it)!=akeC) continue;
        addr_t cont=R<addr_t>(it+fo::ake_parts),list=band(cont)?R<addr_t>(cont+fo::list_items):0; // cont+0x10=list
        int32_t pc=band(list)?R<int32_t>(list+fo::list_count):0; addr_t pa=band(list)?R<addr_t>(list+fo::list_items):0;
        addr_t tof=0; for(int j=0;j<pc&&j<64&&band(pa);j++){ addr_t part=R<addr_t>(pa+fo::arr_data+(addr_t)j*8);
            if(band(part)&&R<addr_t>(part)==tofC){ tof=part; break; } }
        if(tof) out.push_back({it,tof}); } return out; }

int main(int argc,char** argv){
    int frames=argc>1?atoi(argv[1]):25, ms=argc>2?atoi(argv[2]):150; const int W=2400,H=1080;
    g_pid=find_pid("com.axlebolt.standoff2"); if(g_pid<=0){ puts("game not running"); return 2; }
    addr_t akeC=0,gatC=0,tofC=0;
    for(addr_t b:module_bases(g_pid,"libunity.so")){ addr_t a=R<addr_t>(b+rva::ake),g=R<addr_t>(b+rva::gat);
        if(band(a)&&band(g)){ g_base=b; akeC=a; gatC=g; tofC=R<addr_t>(b+rva::tof); break; } }
    if(!g_base){ puts("no base"); return 3; }

    // read rw regions list (addresses only); chunk-scan for registry (early exit) + camera matrix.
    char mp[64]; snprintf(mp,sizeof mp,"/proc/%d/maps",g_pid); FILE* f=fopen(mp,"r"); char line[768];
    std::vector<std::pair<addr_t,addr_t>> rw;
    while(f&&fgets(line,sizeof line,f)){ unsigned long long s=0,e=0; char pm[8]={};
        if(sscanf(line,"%llx-%llx %7s",&s,&e,pm)!=3) continue;
        if(pm[0]!='r'||pm[1]!='w'||strchr(line,'[')) continue; if(strchr(line,'/')&&!strstr(line,"libunity.so")) continue;
        if(s<g_lo||s>=g_hi||e-s<0x1000||e-s>(300ull<<20)) continue; rw.push_back({(addr_t)s,(addr_t)e}); }
    if(f) fclose(f);
    std::vector<uint8_t> buf(0x100000);
    // (1) registry -> players
    std::vector<Player> P; addr_t reg=0;
    for(auto& r:rw){ if(!P.empty())break; for(addr_t a=r.first;a<r.second&&P.empty();a+=0x100000){ size_t c=std::min<addr_t>(0x100000,r.second-a);
        if(!rd(a,buf.data(),c)) continue; for(size_t i=0;i+8<=c;i+=8){ addr_t w; memcpy(&w,buf.data()+i,8); if(w!=gatC) continue;
            auto p=walk_players(a+i,akeC,tofC); if(p.size()>=2){ P=std::move(p); reg=a+i; break; } } } }
    printf("base=0x%llx registry=0x%llx players(with tof)=%zu tofClass=0x%llx\n",(ull)g_base,(ull)reg,P.size(),(ull)tofC);
    if(P.empty()){ puts("no players -> be ALIVE in a populated match"); return 5; }
    // snapshot positions for camera validation
    std::vector<Vec3> pos(P.size()); for(size_t i=0;i<P.size();i++) pos[i]=R<Vec3>(P[i].tof+fo::tof_pos);

    // (2) camera matrix: scan rw for [view|proj] sig, keep the one projecting the MOST players on-screen.
    addr_t camA=0; int bestOn=-1;
    for(auto& r:rw){ for(addr_t a=r.first;a<r.second;a+=0x100000){ size_t c=std::min<addr_t>(0x100000,r.second-a);
        if(!rd(a,buf.data(),c)) continue; const uint8_t* B=buf.data();
        for(size_t o=0;o+128<=c;o+=4){ const float* vw=(const float*)(B+o); if(!viewsig(vw)) continue;
            const float* pj=vw+16; if(!projsig(pj)) continue; int on=0;
            for(auto& p:pos){ float sx,sy,d; if(w2s(vw,pj,p,sx,sy,d,W,H)&&sx>=0&&sx<W&&sy>=0&&sy<H) on++; }
            if(on>bestOn){ bestOn=on; camA=a+o; } } } }
    printf("camera matrix @0x%llx projects %d/%zu players on-screen\n",(ull)camA,bestOn,P.size());
    if(!camA||bestOn<1){ puts("no camera matrix validated -> try again while looking at players"); return 6; }

    // (3) per-frame: read ONLY cached addrs (no scanning) -> screen coords. tracks movement.
    printf("=== ESP feed (W=%d H=%d, %d frames @ %dms) ===\n",W,H,frames,ms);
    for(int fr=0;fr<frames;fr++){ float vw[16],pj[16]; rd(camA,vw,64); rd(camA+64,pj,64);
        addr_t loc=0; for(auto& p:P) if(R<uint8_t>(p.ake+fo::ake_local)) loc=p.ake;
        Vec3 me=loc?R<Vec3>(0):Vec3{}; // self pos for distance (filled below)
        for(auto& p:P){ if(R<uint8_t>(p.ake+fo::ake_local)) me=R<Vec3>(p.tof+fo::tof_pos); }
        printf("[f%02d] ",fr);
        for(size_t i=0;i<P.size();i++){ Vec3 w=R<Vec3>(P[i].tof+fo::tof_pos);
            uint8_t team=R<uint8_t>(P[i].ake+fo::ake_team), lo=R<uint8_t>(P[i].ake+fo::ake_local);
            addr_t st=R<addr_t>(P[i].ake+fo::ake_stats); uint16_t hp=band(st)?R<uint16_t>(st+fo::ylw_hp):0;
            float sx,sy,d; bool on=w2s(vw,pj,w,sx,sy,d,W,H);
            float dist=sqrtf((w.x-me.x)*(w.x-me.x)+(w.y-me.y)*(w.y-me.y)+(w.z-me.z)*(w.z-me.z));
            if(lo){ printf("[SELF t%u %.0fm] ",team,0.f); continue; }
            if(on&&sx>=0&&sx<W&&sy>=0&&sy<H) printf("{t%u hp%u (%.0f,%.0f) %.0fm} ",team,hp,sx,sy,dist);
            else printf("{t%u hp%u offscr %.0fm} ",team,hp,dist); }
        printf("\n"); fflush(stdout); usleep(ms*1000); }
    return 0;
}

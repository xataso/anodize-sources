// partpos.cpp — LAG-FREE Remaster position finder. READ-ONLY. No mass memory harvest: find the registry with
// an EARLY EXIT, walk it to the ~10 ake players (cheap pointer-follow), then for each player walk the parts/
// components list off player+0x28 and dump each part's class + its Vec3@0x10 + byte@0x34. The disasm of
// ake::xdzx proved the position lives in a component hanging off player+0x28; this surfaces which part it is
// (groundish pos, both axes nonzero) and the exact offset — reading only ~100 objects, so the game won't stutter.
// Build: "$CXX" --target=aarch64-linux-android29 -std=c++17 -O2 -static-libstdc++ partpos.cpp -o partpos
// Run:   partpos            (be in a match; standing still is fine)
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
namespace rva { enum : addr_t { ake=0xC202058, gat=0xC203D50 }; }
namespace fo  { enum : addr_t { gat_store=0x30, gzx_objects=0x18, yjk_items=0x10, yjk_count=0x18,
    arr_data=0x20, ake_local=0x44, ake_parts=0x28, part_list=0x10, list_items=0x10, list_count=0x18 }; }

static pid_t find_pid(const char* pkg){ DIR* d=opendir("/proc"); if(!d) return -1; pid_t f=-1;
    while(dirent* e=readdir(d)){ char* z; long v=strtol(e->d_name,&z,10); if(z==e->d_name||*z) continue;
        char q[64],n[256]={}; snprintf(q,sizeof q,"/proc/%ld/cmdline",v);
        int fd=open(q,O_RDONLY); if(fd<0) continue; ssize_t k=read(fd,n,sizeof n-1); close(fd);
        if(k>0&&!strcmp(n,pkg)){ f=(pid_t)v; break; } } closedir(d); return f; }
static std::vector<addr_t> module_bases(int pid,const char* so){ char p[64]; snprintf(p,sizeof p,"/proc/%d/maps",pid);
    FILE* f=fopen(p,"r"); std::vector<addr_t> out; if(!f) return out; char line[1024];
    while(fgets(line,sizeof line,f)){ if(!strstr(line,so)) continue; unsigned long long s=0,e=0,off=1; char pm[8]={};
        if(sscanf(line,"%llx-%llx %7s %llx",&s,&e,pm,&off)==4 && off==0) out.push_back((addr_t)s); }
    fclose(f); return out; }

static std::vector<addr_t> walk_registry(addr_t reg,addr_t akeClass){ std::vector<addr_t> out;
    addr_t store=R<addr_t>(reg+fo::gat_store);  if(!band(store)) return out;
    addr_t yjk=R<addr_t>(store+fo::gzx_objects); if(!band(yjk))  return out;
    int32_t count=R<int32_t>(yjk+fo::yjk_count); if(count<1||count>4096) return out;
    addr_t arr=R<addr_t>(yjk+fo::yjk_items);     if(!band(arr))  return out;
    for(int k=0;k<count&&k<512;k++){ addr_t it=R<addr_t>(arr+fo::arr_data+(addr_t)k*8);
        if(!band(it)||R<addr_t>(it)!=akeClass) continue;
        if(std::find(out.begin(),out.end(),it)==out.end()) out.push_back(it); } return out; }

static bool groundish(const float* v){ for(int i=0;i<3;i++) if(!std::isfinite(v[i])) return false;
    return fabsf(v[0])>0.3f&&fabsf(v[2])>0.3f&&fabsf(v[0])<2000&&fabsf(v[2])<2000&&v[1]>-30&&v[1]<120; }

int main(){
    g_pid=find_pid("com.axlebolt.standoff2"); if(g_pid<=0){ puts("game not running"); return 2; }
    addr_t akeC=0,gatC=0;
    for(addr_t b:module_bases(g_pid,"libunity.so")){ addr_t a=R<addr_t>(b+rva::ake),g=R<addr_t>(b+rva::gat);
        if(band(a)&&band(g)){ g_base=b; akeC=a; gatC=g; break; } }
    if(!g_base){ puts("no valid libunity.so base"); return 3; }

    // EARLY-EXIT registry find: read maps, scan each rw region in 1MiB chunks for gatC, try walk; stop at first hit.
    char mp[64]; snprintf(mp,sizeof mp,"/proc/%d/maps",g_pid); FILE* f=fopen(mp,"r"); char line[768];
    std::vector<std::pair<addr_t,addr_t>> rw;
    while(f&&fgets(line,sizeof line,f)){ unsigned long long s=0,e=0; char pm[8]={};
        if(sscanf(line,"%llx-%llx %7s",&s,&e,pm)!=3) continue;
        if(pm[0]!='r'||pm[1]!='w'||strchr(line,'/')||strchr(line,'[')) continue;
        if(s<g_lo||s>=g_hi||e-s<0x1000||e-s>(300ull<<20)) continue; rw.push_back({(addr_t)s,(addr_t)e}); }
    if(f) fclose(f);
    std::vector<addr_t> players; addr_t reg=0; std::vector<uint8_t> buf(0x100000); long gatHits=0;
    for(auto& r:rw){ if(!players.empty()) break;
        for(addr_t a=r.first; a<r.second && players.empty(); a+=0x100000){ size_t c=std::min<addr_t>(0x100000,r.second-a);
            if(!rd(a,buf.data(),c)) continue;
            for(size_t i=0;i+8<=c;i+=8){ addr_t w; memcpy(&w,buf.data()+i,8); if(w!=gatC) continue; gatHits++;
                auto p=walk_registry(a+i,akeC); if(p.size()>=2){ players=std::move(p); reg=a+i; break; } } } }
    printf("pid=%d base=0x%llx gatC=0x%llx akeC=0x%llx rwRegions=%zu gatHits=%ld registry=0x%llx players=%zu\n",
           g_pid,(ull)g_base,(ull)gatC,(ull)akeC,rw.size(),gatHits,(ull)reg,players.size());
    if(players.empty()){ puts("no players via registry -> be ALIVE in a populated match (not menu/dead/spectating)"); return 5; }

    // for each player, dump parts: class + Vec3@0x10 + byte@0x34. Position component = part with a groundish pos.
    for(size_t pi=0; pi<players.size(); pi++){ addr_t ply=players[pi]; uint8_t loc=R<uint8_t>(ply+fo::ake_local);
        addr_t cont=R<addr_t>(ply+fo::ake_parts); addr_t list=band(cont)?R<addr_t>(cont+fo::part_list):0;
        int32_t cnt=band(list)?R<int32_t>(list+fo::list_count):0; addr_t arr=band(list)?R<addr_t>(list+fo::list_items):0;
        printf("\nplayer[%zu]=0x%llx local=%u parts=%d\n",pi,(ull)ply,loc,cnt);
        if(cnt<=0||cnt>64||!band(arr)) continue;
        for(int k=0;k<cnt;k++){ addr_t part=R<addr_t>(arr+fo::arr_data+(addr_t)k*8); if(!band(part)) continue;
            addr_t kls=R<addr_t>(part); float v[3]; rd(part+0x10,v,12); uint8_t t=R<uint8_t>(part+0x34);
            printf("  part[%d]@0x%llx klass=0x%llx  v@0x10=(%.2f,%.2f,%.2f) b@0x34=%u%s\n",
                   k,(ull)part,(ull)kls,v[0],v[1],v[2],t, groundish(v)?"  <-- POS?":""); }
    }
    return 0;
}

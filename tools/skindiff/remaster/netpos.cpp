// Standoff2 remaster: pointer-graph position finder from the netcode entity (authorized, own device, READ-ONLY).
// netmove proved position is NOT in the net-object nor one hop via +0x28/+0x50. ECS: identity object and
// transform are separate, linked by a pointer chain of unknown length. So BFS the pointer graph out of a
// few net-object roots (depth<=3, visited-deduped), harvest every world-pos-looking float Vec3 reachable,
// diff over a move window, and print the moving ones WITH their offset path back to the net-object. That
// path is the link to wire into extern_read.cpp. Root id(+0x10)/owner(+0x30) printed for correlation.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ netpos.cpp -o netpos
// Run:   netpos [klass_hex=79f1813610] [sleep=8] [roots=16]   (players MOVE during the window)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>
#include <deque>
#include <unordered_set>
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
static bool posish(float x,float y,float z){
    if(!std::isfinite(x)||!std::isfinite(y)||!std::isfinite(z)) return false;
    if(fabsf(x)>2000||fabsf(z)>2000||fabsf(y)>500) return false;
    if(fabsf(x)<1e-3&&fabsf(y)<1e-3&&fabsf(z)<1e-3) return false;
    return true;
}
struct Cand { addr_t a; int root; std::string path; };

int main(int argc,char** argv){
    addr_t KLASS=argc>1?(addr_t)strtoull(argv[1],0,16):0x79f1813610ULL;
    int slp=argc>2?atoi(argv[2]):8; int nroots=argc>3?atoi(argv[3]):16;
    pid_t pid=find_pid("com.axlebolt.standoff2"); if(pid<=0){ puts("game not running"); return 2; }
    char p[64]; snprintf(p,sizeof p,"/proc/%d/mem",pid); mem_fd=open(p,O_RDONLY); if(mem_fd<0){ puts("need root"); return 3; }
    char mp[64]; snprintf(mp,sizeof mp,"/proc/%d/maps",pid); FILE* f=fopen(mp,"r"); char line[768];
    std::vector<std::pair<addr_t,addr_t>> rw; addr_t lo=~0ULL,hi=0;
    while(f&&fgets(line,sizeof line,f)){ unsigned long s=0,e=0; char pm[8]={};
        if(sscanf(line,"%lx-%lx %7s",&s,&e,pm)!=3) continue;
        if(pm[0]!='r'||pm[1]!='w'||strchr(line,'/')||strchr(line,'[')) continue;
        if(s<0x7000000000ULL||s>=0x8000000000ULL) continue; if(e-s<0x1000||e-s>(300ull<<20)) continue;
        rw.push_back({(addr_t)s,(addr_t)e}); if(s<lo)lo=s; if(e>hi)hi=e; }
    if(f) fclose(f); if(hi){ g_lo=lo; g_hi=hi; }
    std::vector<addr_t> inst; std::vector<uint8_t> buf;
    for(auto& r:rw){ size_t len=r.second-r.first; buf.resize(len);
        if(pread(mem_fd,buf.data(),len,(off_t)r.first)!=(ssize_t)len) continue;
        for(size_t i=0;i+8<=len;i+=8){ addr_t v; memcpy(&v,buf.data()+i,8); if(v==KLASS) inst.push_back(r.first+i); }
        if((int)inst.size()>=nroots*4) break; }
    printf("pid=%d klass=0x%llx instances>=%zu  BFS %d roots depth<=3\n",pid,(ull)KLASS,inst.size(),nroots);
    if(inst.empty()){ puts("no instances -> klass stale; re-run krm_scan"); return 4; }

    // BFS pointer graph; harvest pos-like Vec3 candidates with path
    const int MAXD=3; std::unordered_set<addr_t> seen; std::vector<Cand> cands; std::unordered_set<addr_t> candset;
    for(int ri=0; ri<nroots && ri<(int)inst.size(); ri++){
        std::deque<std::tuple<addr_t,int,std::string>> q; q.push_back({inst[ri],0,""});
        while(!q.empty()){
            auto [node,depth,path]=q.front(); q.pop_front();
            if(!seen.insert(node).second) continue;
            uint8_t b[0x100]; if(!LR(node,b,sizeof b)) continue;
            for(int o=0;o+12<=0x100;o+=4){ float x,y,z; memcpy(&x,b+o,4); memcpy(&y,b+o+4,4); memcpy(&z,b+o+8,4);
                if(posish(x,y,z)){ addr_t ca=node+o; if(candset.insert(ca).second){
                    char buf2[16]; snprintf(buf2,sizeof buf2,"+0x%x",o); cands.push_back({ca,ri,path+buf2}); } } }
            if(depth<MAXD) for(int o=0;o+8<=0x100;o+=8){ addr_t ptr; memcpy(&ptr,b+o,8);
                if(in_band(ptr)&&!seen.count(ptr)){ char buf2[16]; snprintf(buf2,sizeof buf2,"+0x%x",o);
                    q.push_back({ptr,depth+1,path+buf2+"->"}); } }
            if(seen.size()>40000||cands.size()>8000) break;
        }
        if(seen.size()>40000||cands.size()>8000) break;
    }
    printf("harvested %zu pos-like Vec3 candidates; MOVE for %ds...\n",cands.size(),slp); fflush(stdout);
    std::vector<float> A(cands.size()*3), B(cands.size()*3);
    for(size_t i=0;i<cands.size();i++) LR(cands[i].a,&A[i*3],12);
    sleep(slp);
    for(size_t i=0;i<cands.size();i++) LR(cands[i].a,&B[i*3],12);

    int shown=0;
    for(size_t i=0;i<cands.size();i++){
        float dx=B[i*3]-A[i*3],dy=B[i*3+1]-A[i*3+1],dz=B[i*3+2]-A[i*3+2];
        float disp=sqrtf(dx*dx+dy*dy+dz*dz);
        if(disp<0.25f||disp>300.f) continue;
        uint32_t id=0; uint8_t ow=0; LR(inst[cands[i].root]+0x10,&id,4); LR(inst[cands[i].root]+0x30,&ow,1);
        printf("MOVED d=%.2f  root[%d]id=%u owner=%u  path=%s  @0x%llx  (%.2f,%.2f,%.2f)->(%.2f,%.2f,%.2f)\n",
               disp,cands[i].root,id,ow,cands[i].path.c_str(),(ull)cands[i].a,
               A[i*3],A[i*3+1],A[i*3+2],B[i*3],B[i*3+1],B[i*3+2]);
        if(++shown>=200){ puts("...(cap)"); break; }
    }
    if(!shown) puts("no reachable Vec3 moved -> deepen BFS (depth 4) or position lives off a non-pointer handle/index");
    return 0;
}

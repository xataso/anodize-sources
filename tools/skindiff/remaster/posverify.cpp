// posverify.cpp — verify a Remaster position klass: true count, per-OBJECT move trace, team split,
// distinct-player dedupe. READ-ONLY. Confirms klass 0x79a21b4ee0 @ +0x10 (pos) / +0x34 (team) from pinpos.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ posverify.cpp -o posverify
// Run:   posverify [klass_hex=79a21b4ee0] [posoff_hex=10] [teamoff_hex=34] [sleep=8]
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <map>
#include <algorithm>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
using addr_t = uintptr_t; using ull = unsigned long long;
static int mem_fd=-1;
static bool LR(addr_t a,void* d,size_t n){ return pread(mem_fd,d,n,(off_t)a)==(ssize_t)n; }
static pid_t find_pid(const char* pkg){
    DIR* d=opendir("/proc"); if(!d) return -1; pid_t f=-1;
    while(dirent* e=readdir(d)){ char* z; long v=strtol(e->d_name,&z,10); if(z==e->d_name||*z) continue;
        char p[64],n[256]={}; snprintf(p,sizeof p,"/proc/%ld/cmdline",v);
        int fd=open(p,O_RDONLY); if(fd<0) continue; ssize_t k=read(fd,n,sizeof n-1); close(fd);
        if(k>0&&!strcmp(n,pkg)){ f=(pid_t)v; break; } } closedir(d); return f;
}
int main(int argc,char** argv){
    addr_t KLASS=argc>1?(addr_t)strtoull(argv[1],0,16):0x79a21b4ee0ULL;
    int POFF=argc>2?(int)strtol(argv[2],0,16):0x10;
    int TOFF=argc>3?(int)strtol(argv[3],0,16):0x34;
    int slp=argc>4?atoi(argv[4]):8;
    pid_t pid=find_pid("com.axlebolt.standoff2"); if(pid<=0){ puts("game not running"); return 2; }
    char p[64]; snprintf(p,sizeof p,"/proc/%d/mem",pid); mem_fd=open(p,O_RDONLY); if(mem_fd<0){ puts("need root"); return 3; }
    char mp[64]; snprintf(mp,sizeof mp,"/proc/%d/maps",pid); FILE* f=fopen(mp,"r"); char line[768];
    std::vector<std::pair<addr_t,addr_t>> rw;
    while(f&&fgets(line,sizeof line,f)){ unsigned long s=0,e=0; char pm[8]={};
        if(sscanf(line,"%lx-%lx %7s",&s,&e,pm)!=3) continue;
        if(pm[0]!='r'||pm[1]!='w'||strchr(line,'/')||strchr(line,'[')) continue;
        if(s<0x7000000000ULL||s>=0x8000000000ULL) continue; if(e-s<0x1000||e-s>(300ull<<20)) continue;
        rw.push_back({(addr_t)s,(addr_t)e}); }
    if(f) fclose(f);
    // enumerate ALL instances (object +0x0 == KLASS), no cap
    std::vector<addr_t> inst; std::vector<uint8_t> buf;
    for(auto& r:rw){ size_t len=r.second-r.first; buf.resize(len);
        if(pread(mem_fd,buf.data(),len,(off_t)r.first)!=(ssize_t)len) continue;
        for(size_t i=0;i+8<=len;i+=8){ addr_t v; memcpy(&v,buf.data()+i,8); if(v==KLASS) inst.push_back(r.first+i); } }
    printf("pid=%d klass=0x%llx posoff=0x%x teamoff=0x%x  instances=%zu\n",pid,(ull)KLASS,POFF,TOFF,inst.size());
    if(inst.empty()){ puts("no instances -> klass stale (relaunch/ASLR); re-run pinpos to re-fingerprint"); return 4; }

    std::vector<float> A(inst.size()*3,0);
    for(size_t i=0;i<inst.size();i++) LR(inst[i]+POFF,&A[i*3],12);
    printf("snapshot A done; MOVE for %ds...\n",slp); fflush(stdout); sleep(slp);
    std::vector<float> B(inst.size()*3,0);
    for(size_t i=0;i<inst.size();i++) LR(inst[i]+POFF,&B[i*3],12);
    // per-object move trace + team byte; dedupe distinct live players by rounded (x,z)
    int movers=0, printed=0;
    std::map<std::pair<int,int>,int> distinct;   // (round x, round z) -> team
    std::map<int,int> teamtally;
    for(size_t i=0;i<inst.size();i++){
        float* a=&A[i*3]; float* b=&B[i*3];
        float d=sqrtf((b[0]-a[0])*(b[0]-a[0])+(b[1]-a[1])*(b[1]-a[1])+(b[2]-a[2])*(b[2]-a[2]));
        bool mv=d>0.25f&&d<300.f; if(mv) movers++;
        uint8_t team=0; LR(inst[i]+TOFF,&team,1);
        bool live=std::isfinite(b[0])&&(fabsf(b[0])+fabsf(b[2])>0.5f);
        if(live){ auto key=std::make_pair((int)lroundf(b[0]*2),(int)lroundf(b[2]*2));
                  if(distinct.find(key)==distinct.end()){ distinct[key]=team; teamtally[team]++; } }
        if(printed<40){ printf("  obj=0x%llx (%.2f,%.2f,%.2f)->(%.2f,%.2f,%.2f) d=%.2f team=%u%s\n",
            (ull)inst[i],a[0],a[1],a[2],b[0],b[1],b[2],d,team,mv?"  MOVED":""); printed++; }
    }
    printf("\nmovers=%d/%zu  distinct live players=%zu\n",movers,inst.size(),distinct.size());
    printf("team split:"); for(auto& kv:teamtally) printf(" team%d=%d",kv.first,kv.second); puts("");
    printf("--- distinct player feed (what the ESP would draw) ---\n");
    for(auto& kv:distinct) printf("  (%.1f, %.1f) team=%d\n",kv.first.first/2.0,kv.first.second/2.0,kv.second);
    if(movers>=2 && distinct.size()>=2 && distinct.size()<=24) puts("\nPOS+TEAM LOOK CONFIRMED");
    else puts("\nnot conclusive -> try other posoff/teamoff or re-run during active movement");
    return 0;
}

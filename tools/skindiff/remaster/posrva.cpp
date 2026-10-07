// posrva.cpp — map the Remaster position klass (pos@0x10, team@0x34; confirmed heap-ptr 0x79a21b4ee0 by
// posverify/pinpos) to a STABLE TypeInfo RVA, so the ESP resolves it from g_base each launch with NO motion
// calibration. READ-ONLY. For every candidate per-entity class slot in offsets.hpp it resolves klass=*(base+rva),
// enumerates instances (obj+0==klass), counts how many have a clean groundish pos@0x10, and (after a move window)
// how many moved. The position klass = the slot with many clean, moving pos instances + a 2-value team@0x34.
// Build: "$CXX" --target=aarch64-linux-android29 -std=c++17 -O2 -static-libstdc++ posrva.cpp -o posrva
// Run:   posrva [sleep=6]      (MOVE around during the window)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <map>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
using addr_t = uintptr_t; using ull = unsigned long long;
static int mem_fd=-1; static addr_t g_lo=0x7000000000ULL,g_hi=0x8000000000ULL;
static bool in_band(addr_t v){ return v>=g_lo&&v<g_hi; }
static bool LR(addr_t a,void* d,size_t n){ return pread(mem_fd,d,n,(off_t)a)==(ssize_t)n; }
template<class T> static T R(addr_t a){ T v{}; LR(a,&v,sizeof v); return v; }
static pid_t find_pid(const char* pkg){ DIR* d=opendir("/proc"); if(!d) return -1; pid_t f=-1;
    while(dirent* e=readdir(d)){ char* z; long v=strtol(e->d_name,&z,10); if(z==e->d_name||*z) continue;
        char p[64],n[256]={}; snprintf(p,sizeof p,"/proc/%ld/cmdline",v);
        int fd=open(p,O_RDONLY); if(fd<0) continue; ssize_t k=read(fd,n,sizeof n-1); close(fd);
        if(k>0&&!strcmp(n,pkg)){ f=(pid_t)v; break; } } closedir(d); return f; }
static std::vector<addr_t> module_bases(int pid,const char* so){ char p[64]; snprintf(p,sizeof p,"/proc/%d/maps",pid);
    FILE* f=fopen(p,"r"); std::vector<addr_t> out; if(!f) return out; char line[1024];
    while(fgets(line,sizeof line,f)){ if(!strstr(line,so)) continue; unsigned long s=0,e=0,off=1; char pm[8]={};
        if(sscanf(line,"%lx-%lx %7s %lx",&s,&e,pm,&off)==4 && off==0) out.push_back((addr_t)s); }
    fclose(f); return out; }
static bool cleanpos(const float* v){ for(int i=0;i<3;i++) if(!std::isfinite(v[i])) return false;
    if(fabsf(v[0])>2000||fabsf(v[2])>2000) return false; if(v[1]<-30||v[1]>120) return false;
    return fabsf(v[0])+fabsf(v[2])>1.0f; }

struct Slot{ const char* name; addr_t rva; };
int main(int argc,char** argv){
    int slp=argc>1?atoi(argv[1]):6;
    pid_t pid=find_pid("com.axlebolt.standoff2"); if(pid<=0){ puts("game not running"); return 2; }
    char p[64]; snprintf(p,sizeof p,"/proc/%d/mem",pid); mem_fd=open(p,O_RDONLY); if(mem_fd<0){ puts("need root"); return 3; }
    // g_base = relocated libunity.so (reject the raw whole-file map by requiring in-band ake class ptr)
    addr_t base=0; for(addr_t b:module_bases(pid,"libunity.so")){ addr_t a=R<addr_t>(b+0xC202058);
        if(a>=0x7000000000ULL&&a<0x8000000000ULL){ base=b; break; } }
    if(!base){ puts("no valid libunity.so base"); return 4; }
    char mp[64]; snprintf(mp,sizeof mp,"/proc/%d/maps",pid); FILE* f=fopen(mp,"r"); char line[768];
    std::vector<std::pair<addr_t,addr_t>> rw; addr_t lo=~0ULL,hi=0;
    while(f&&fgets(line,sizeof line,f)){ unsigned long s=0,e=0; char pm[8]={};
        if(sscanf(line,"%lx-%lx %7s",&s,&e,pm)!=3) continue;
        if(pm[0]!='r'||pm[1]!='w'||strchr(line,'/')||strchr(line,'[')) continue;
        if(s<0x7000000000ULL||s>=0x8000000000ULL) continue; if(e-s<0x1000||e-s>(300ull<<20)) continue;
        rw.push_back({(addr_t)s,(addr_t)e}); if(s<lo)lo=s; if(e>hi)hi=e; }
    if(f) fclose(f); if(hi){ g_lo=lo; g_hi=hi; }
    printf("pid=%d base=0x%llx regions=%zu\n",pid,(ull)base,rw.size());

    // candidate per-entity classes that might carry a transform (from offsets.hpp typeinfo)
    Slot slots[]={{"ake/Player",0xC202058},{"dwc/Transforms",0xC2031A8},{"jgi/Model",0xC204D68},
        {"tof/Movement",0xC208230},{"nip/Navigation",0xC2062C0},{"eir/Rotation",0xC203498},
        {"stn/Actor",0xC207E00},{"hbu/Transport",0xC204278},{"ios/CameraComp",0xC2049C0},
        {"mfc/NetObject",0xC205CE8},{"qdp/Visibility",0xC207118},{"drop/Drop",0xC2062D8},
        {"nip2/nav",0xC2062C0}};
    const int NS=sizeof(slots)/sizeof(slots[0]);
    addr_t klass[16]={}; std::vector<addr_t> inst[16];
    for(int s=0;s<NS;s++){ klass[s]=R<addr_t>(base+slots[s].rva);
        if(!in_band(klass[s])) continue; }

    // enumerate instances of each candidate klass (obj+0 == klass), cap 64 each
    std::vector<uint8_t> buf;
    for(auto& r:rw){ size_t len=r.second-r.first; buf.resize(len);
        if(pread(mem_fd,buf.data(),len,(off_t)r.first)!=(ssize_t)len) continue;
        for(size_t i=0;i+8<=len;i+=8){ addr_t v; memcpy(&v,buf.data()+i,8);
            for(int s=0;s<NS;s++) if(v==klass[s]&&in_band(klass[s])&&inst[s].size()<64) inst[s].push_back(r.first+i); } }

    // snapshot pos@0x10 for every instance, move window, re-read
    struct Row{ int s; addr_t a; float v[3]; };
    std::vector<Row> rows;
    for(int s=0;s<NS;s++) for(addr_t a:inst[s]){ Row r{s,a,{}}; LR(a+0x10,r.v,12); rows.push_back(r); }
    printf("enumerated; MOVE for %ds...\n",slp); fflush(stdout); sleep(slp);

    int cleanN[16]={}, moveN[16]={}; std::map<int,int> teamv[16];
    for(auto& r:rows){ float b[3]; if(!LR(r.a+0x10,b,12)) continue;
        if(cleanpos(b)){ cleanN[r.s]++;
            float d=sqrtf((b[0]-r.v[0])*(b[0]-r.v[0])+(b[1]-r.v[1])*(b[1]-r.v[1])+(b[2]-r.v[2])*(b[2]-r.v[2]));
            if(d>0.2f&&d<300.f) moveN[r.s]++;
            uint8_t t=R<uint8_t>(r.a+0x34); if(t<=8) teamv[r.s][t]++; } }

    puts("=== candidate class -> pos@0x10/team@0x34 fitness ===");
    for(int s=0;s<NS;s++){ if(!in_band(klass[s])) { printf("  %-16s rva=0xC20%04llx  klass OOB\n",slots[s].name,(ull)(slots[s].rva&0xFFFF)); continue; }
        printf("  %-16s rva=0x%llx klass=0x%llx  inst=%zu cleanpos=%d moved=%d  team@0x34:{",
               slots[s].name,(ull)slots[s].rva,(ull)klass[s],inst[s].size(),cleanN[s],moveN[s]);
        for(auto& kv:teamv[s]) printf("%d:%d ",kv.first,kv.second); puts("}"); }
    puts("\nposition klass = the row with high cleanpos+moved and a 2-value team@0x34 (expect ~1:N 2:N).");
    return 0;
}
